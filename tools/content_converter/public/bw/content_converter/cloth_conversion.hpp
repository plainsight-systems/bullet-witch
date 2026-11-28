#ifndef BW_CONTENT_CONVERTER_CLOTH_CONVERSION_HPP
#define BW_CONTENT_CONVERTER_CLOTH_CONVERSION_HPP
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Responsibility: the pure steps that make a model's cloth and bodies from
// its mesh and skeleton (docs/architecture/cloth.md, "Conversion"): one
// layer of the garment, the weld, the fixed set and the distance
// from it, the simulation sheet sampled from the garment, the sheet's bone
// weights, the max distances, the backstops, the tethers, the reference
// bone, the rendered vertices' binding and blend, and the bodies, fitted,
// kept under the garment and kept in its reach. Each is a function
// of its arguments alone; conversion.hpp's "Cloth and bodies" calls them in
// order for each model and writes the cloth, bodies and mesh assets
// (bw/cloth/cloth_asset.hpp, bw/cloth/bodies_asset.hpp,
// bw/rendering/geometry/mesh_asset.hpp, rules 8 and 15). No step names a
// model, a bone or an outfit: which bones sway is the description's
// `garment` statement (rig_text.hpp).
//
// Terms. Positions are in the model's space at the bind pose, metres, y
// up. A surface is vertices with a position, a unit normal and up to
// cloth::kMaxParticleInfluences bone weights (a slot of weight 0 unused),
// and triangles of three vertex indices. A vertex is on a bone when its
// weight to it is above 0. A sway bone is one the `garment` statement's
// prefixes name; a chain bone is one a node of the description's chains
// drives (the hair). The garment is the triangles with a vertex on a sway
// bone; the body surface the triangles with no vertex on a sway bone or a
// chain bone. A piece is a set of vertices connected through triangles. Distance along
// the sheet between two vertices is the shortest path over the sheet's
// triangle edges, each edge its length. A boundary vertex is a vertex of an
// edge one triangle uses. The median of a list is its element at index
// floor(n / 2) once sorted ascending; round() is to the nearest integer,
// halves away from 0.
// Preconditions of every rule below: each triangle index of a surface is
// below its vertex count; each bone a weight is on is a bone of the
// skeleton, below the size of `sway`, `parents` and `bind` where the call
// takes them; each bone transform of `bind` is invertible. conversion.hpp's
// "Cloth and bodies" fails a model whose input breaks one
// (ClothInputInvalid).
//
// Which sheet. Rules 1 and 2 make W from one `garment` statement's
// triangles: one layer, welded. Rules 3 and 12 run on W, and
// rule 12 makes the simulation sheet from it. Rules 4 to 9 run on the
// simulation sheets of the model's garments taken as one particle set:
// "the sheet" there is that set and its fixed vertices are the particles
// rule 12 marks fixed. Rules 10, 13 and 14 make the bodies. The order the
// rules run in is conversion.hpp's ("Cloth and bodies"); each new rule
// below says where it sits in it.
//
// Contract.
//   1. one_layer(garment, axis) keeps one layer of a garment drawn as two.
//      It runs before the weld, on vertices split at seams, so here two
//      corners are one place when a chain of corners, each within
//      kWeldDistance of the next, joins them. Two triangles are a pair
//      when each corner of either lies within kLayerOffset of a corner of
//      the other (coincident layers and layers offset by under 2 mm
//      alike); triangles are paired in index order, each with the
//      lowest-numbered later triangle still unpaired that is its pair. Of
//      each pair the triangle kept is the one whose face, by its winding,
//      is turned away from `axis` at its centroid, the lower-numbered when
//      both or neither is, and the other is its twin. An edge is shared when exactly two kept
//      triangles have its two ends as the same places, and a piece is a
//      set of kept triangles connected through shared edges. Then, in each
//      piece, one orientation is propagated across shared edges from the
//      piece's lowest-numbered triangle: each triangle is decided once,
//      against the neighbour it is reached from as that neighbour was
//      decided, a neighbour swapped for its twin counted as itself
//      reversed, and a triangle that disagrees with it is swapped for its
//      twin; one with no twin has its winding reversed. Last, a piece
//      whose triangles' areas times their facing away from `axis` (the
//      cosine between the face normal and the direction from the axis to
//      the centroid) sum below 0 is turned whole: every triangle swapped
//      for its twin, or reversed where it has none. So a sheet's faces
//      look away from the body over most of its area whichever triangle
//      the propagation began at. Vertices are kept as given.
//      This project's rule: the sources leave double-sided panels to the
//      author to remove, and the game's garments are drawn double-sided.
//   2. weld_sheet(sheet) welds vertices within kWeldDistance, each to the
//      vertex the first earlier vertex within kWeldDistance, in vertex
//      order, was welded to, so a chain of welds ends at its first vertex,
//      which keeps its position and weights; remaps the triangles; drops
//      each triangle that names one vertex twice or has an area of 0, then
//      every vertex no triangle names, the rest in their order. Each
//      vertex's normal is then the normalized sum of the unit normals of
//      its triangles in the sheet's winding, a vertex whose sum is 0
//      keeping its input normal, as the step makes its output normals
//      (bw/cloth/simulation.hpp, step 9), so the bind normals, the matching, the
//      backstops and the binding agree with what the step puts out at the
//      bind pose.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Editor/ClothingSystemEditor/Private/ClothingAssetFactory.cpp:356-397,
//      434-438, 471-475
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAsset/Source/ChaosClothAsset/Public/ChaosClothAsset/
//      ClothGeometryTools.h:98-102 (degenerate triangles and unused vertices removed)
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
//      ChaosClothAsset/ClothDataflowTools.cpp:52-139 (the import's weld, threshold 0.00002)
//      The distance of 1 mm is this project's: the source's 0.00002 does
//      not join the game's split vertices.
//  11. (No rule.) Pieces of W are joined by the weld alone: two pieces that
//      lie near each other and share no welded vertex stay two pieces, as
//      a garment of separate panels is, and rule 12 samples each alone.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
//      ChaosClothAsset/RemeshNode.cpp:1557-1602 (pieces are joined only by the seams the
//      asset states)
//      Not built: stitches between pieces. The source's seams are authored
//      data; the game's garments state none beyond vertices drawn at one
//      place, which the weld joins.
//   3. fixed_vertices(sheet, sway) is, per vertex, whether none of its
//      weights is on a sway bone (`sway` holds one flag a skeleton bone).
//      distances_from_fixed(sheet, fixed) is, per vertex, its distance
//      along the sheet from the nearest fixed vertex, 0 for a fixed vertex
//      and +infinity for one no fixed vertex reaches: its L. Both run on W,
//      after rule 2, and rule 12 takes L. On the simulation sheet the
//      fixed particles are rule 12's: they keep their weights (4) and are
//      the kinematic set (5). This project's rule: the source paints its
//      kinematic set; here it is the geometry the original's own weights
//      hold to the body, carried to the sheet by L.
//  12. simulation_sheet(sheet, distances, out), after rule 3 and before
//      rule 4, makes the sheet the solver runs on from W (`sheet`): a
//      closed piece is sampled at an even spacing, an open piece keeps its
//      own triangles (c, k); `distances` is W's L (rule 3). Directions are about
//      the vertical line through the model's origin: direction t is the
//      horizontal unit vector (sin t, 0, cos t), t = 0 the model's front
//      (+z), t = pi / 2 along +x. Each piece of W, in the order of its
//      lowest vertex, is taken alone and from its own triangles only:
//      a. Spacing: h is the larger of kMinSheetSpacing and the median
//         length of W's edges, each edge once, over the whole of W.
//      b. Rays: with y_max and y_min the heights of the piece's highest and
//         lowest vertex, n_y = max(2, floor((y_max - y_min) / (h /
//         kProfileStepsPerSpacing)) + 1) heights y_i = y_max - kRayEndInset
//         - i (y_max - y_min - 2 kRayEndInset) / (n_y - 1), i = 0 at the
//         top. A ray at height y in direction t starts at (0, y, 0); its
//         hit is the point at the greatest distance above 0 where it
//         crosses a triangle of the piece, edges included (a triangle ABC
//         for which dot(B - A, cross(direction, C - A)) is under 1e-12 in
//         magnitude is passed over),
//         the first triangle in order among equals, with that triangle and
//         the point's barycentrics.
//      c. Columns: r is the mean distance of the piece's vertices from the
//         vertical line. Of kExtentDirections directions t_a = 2 pi a /
//         kExtentDirections - pi, one hits when a ray at one of the heights
//         y_0, y_2, y_4, ... hits. The gap is the longest circular run of
//         directions that do not hit, the first of equals by its first
//         direction; a piece no direction hits gives nothing. With n_c =
//         max(kMinClosedColumns, round(2 pi r / h)), the piece is closed
//         when the gap's angle (its count times 2 pi / kExtentDirections)
//         is under 2 pi / n_c: it takes n_c columns at t_j = 2 pi j / n_c,
//         and column n_c - 1 neighbours column 0. Otherwise it is open and
//         is not sampled: d to j do not run on it, and k gives its part of
//         the sheet.
//      d. Profiles: a column's samples are its rays' hits at y_0 down to
//         y_{n_y - 1}, from its first hit to its last. A run of heights
//         that miss between two hits is bridged when the two hits are
//         joined (f), the profile going on across it by the straight
//         segment between them; otherwise the profile is cut there. The
//         column's profile is its longest uncut stretch by count of
//         samples, the first of equals, and its length is the sum of the
//         straight distances between consecutive samples. A column with no
//         hit or with a one-sample profile has no profile.
//      e. Rows: with M the median length over the columns that have a
//         profile (a piece with none gives nothing), m = max(2, round(M /
//         h)) intervals make rows 0 to m. A column whose profile length
//         divided by m is under kMinRowSpacingFraction h is left out, M
//         and m kept: its cells
//         would be slivers, on which the bending rule's move is unbounded.
//         In every other column the node of row k lies at arc length k / m
//         of the profile's length along it: on the first segment whose far
//         end lies at that arc length or beyond, the last segment when
//         none does, at the fraction f of the segment clamped to 0 to 1 (0
//         on a segment of length 0). So row 0 is the piece's top edge and
//         row m its hem in every column, and the rows line up.
//      f. Joined: two samples or nodes are joined when both exist and
//         their way along W is at most their straight distance plus
//         kFoldDetour h. A sample's anchors are its hit triangle's three
//         corners; a profile node's are the corners of both samples' hit
//         triangles at the ends of its segment, a node on a bridge
//         included; a filled node's (g) are both its end nodes' anchors;
//         each anchor is taken with its straight distance from the node.
//         The way is the straight distance when the two lie on one W
//         triangle: a sample's is its hit triangle, a profile node's that
//         of its segment's nearer sample (the far one when f is 0.5 or
//         more), and a filled node has none. Otherwise it is the least,
//         over an anchor of each, of the first's distance to its anchor,
//         the distance along W between the anchors and the second's
//         distance to its anchor.
//      g. Row fill: in each row, through the columns in order, from each
//         existing node (a filled one included) to the next existing node
//         along the row, across column n_c - 1 to column 0 on a closed
//         piece only and never round to the node itself, the missing nodes
//         between are filled when the two ends are joined: the node of
//         column x between ends at columns j and e lies at the fraction (x
//         - j) / (e - j) of the straight line from the first end to the
//         second. Left-out columns and columns with no profile are filled
//         this way too.
//      h. Triangles: for each cell, rows k from 0 to m - 1, then each
//         column j with a neighbour j + 1, with a = (k, j), b = (k, j + 1),
//         c = (k + 1, j + 1), d = (k + 1, j): when a to b, b to c, d to c,
//         a to d and a diagonal are joined, two triangles split along the
//         joined diagonal, the shorter when both are (a to c on equal
//         lengths): (a, b, c) and (a, c, d) along a to c, (a, b, d) and (b,
//         c, d) along b to d. Otherwise, of abc, acd, abd and bcd, those
//         whose three nodes are joined in pairs, the one of least
//         perimeter, the first in that order of equals; none when there is
//         none. Then a triangle whose normal (B - A) x (C - A) has a
//         horizontal part pointing toward the line (its dot with the
//         centroid's (x, 0, z) below 0) has its second and third corners
//         swapped, so every face looks away from the line.
//      i. Small pieces: a set of the piece's triangles connected through
//         shared nodes with fewer than kMinSheetPieceTriangles triangles
//         is dropped.
//      j. Particles: the nodes a kept triangle names, numbered after the
//         earlier pieces' in order of first use by the kept triangles in
//         the order of h, corners as wound. A sample's attributes are the
//         barycentric blend of its triangle's corners' weights, bone by
//         bone, and L; a profile node's the blend of its segment's two
//         samples', 1 - f and f; a filled node's the blend of its ends', by
//         its fraction. A particle's weights are its bones of blended
//         weight above 0, the largest cloth::kMaxParticleInfluences (by
//         weight, then the lower bone), normalized to sum 1. A particle is
//         fixed when its L is under kFixedSpacingFraction h; one whose
//         blend takes a vertex of infinite L has no finite L and is not
//         fixed. Normals are made as rule 2 makes them, a vertex whose sum
//         is 0 taking (0, 1, 0).
//      k. Open pieces: the particles of an open piece are its vertices of
//         W in their order, numbered after the earlier pieces', each with
//         its position and normal as in W, its L, and its weights as j
//         makes a particle's from blended weights (the largest
//         cloth::kMaxParticleInfluences, normalized). Its triangles are
//         W's, in their order and winding. A particle is fixed when its L
//         is 0: rule 3's fixed vertices, not j's band.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Editor/ClothingSystemEditor/Private/ClothingAssetFactory.cpp:356-397,
//         434-475 (the simulation mesh is the section's welded vertices and its own triangles)
//         This project's rule, which pieces are sampled: rays about the
//         vertical line lay columns round a piece that rings the body. On
//         an open piece the extent in direction changes with height, and
//         columns that each take the same number of rows then give cells
//         of unequal height: slivers at its ends, or, with those columns
//         left out, a part of the piece with no particles.
//      A piece of the result with no fixed particle is not given one; rule
//      5 names it. SheetEmpty, index 0, when no piece gives a triangle.
//      This project's rule. It stands in for the source's authoring path,
//      which hands the solver a simulation mesh made apart from the render
//      mesh, evenly meshed and without folds, and remeshes it at the
//      input's average edge length.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Public/
//      ChaosClothAsset/RemeshNode.h:48-81
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
//      ChaosClothAsset/RemeshNode.cpp:1563
//      Not built: remeshing in a 2D pattern space; the game's garments have
//      no pattern, so the sheet is sampled in space.
//      kFoldDetour is this project's: the deepest pleat of the game's
//      garments measures 4.6 spacings of detour and is joined; a slit's
//      detour is 20 to 30 and is not.
//   4. sheet_weights(sheet, fixed, body) gives each vertex of the sheet
//      its weights: a fixed vertex keeps its own and counts as matched;
//      every other is matched when the closest point of the body surface
//      lies within kTransferRadiusFraction of the sheet's box diagonal and
//      the angle between their normals is within kTransferNormalDegrees,
//      or within it of pi (the flipped-normal retry), and then takes the
//      closest triangle's three vertices' weights blended by the point's
//      barycentrics, renormalized. The vertices left are filled by weight
//      inpainting: Q = -L + L M^-1 L, L the cotangent Laplacian with no
//      area term and M the mixed Voronoi areas, a triangle whose twice area
//      is at or under 2e-8 taking an equilateral triangle's cotangents and
//      1e-8 / 3 as each corner's area; matched rows fixed; solved per bone
//      column, x_v = Q_vv^-1 (-Q_vf x_f), for the columns with a fixed
//      value, by a dense solve. Then values at or under
//      kWeightDropThreshold dropped, each clamped to 0 to 1, normalized,
//      the largest cloth::kMaxParticleInfluences kept and normalized
//      again; then kSmoothingPasses passes over the filled vertices and
//      the matched vertices within the transfer radius of one along the
//      sheet, the fixed vertices left out, in vertex order, each moving
//      toward the uniform mean of its neighbours' weights by
//      kSmoothingStrength, in place, clamped and normalized.
//      PieceUnmatched, index the piece's lowest vertex, when a piece has no
//      fixed and no matched vertex: its system has no fixed row.
//      WeightsUnsolved, index the vertex, when the dense solve meets a
//      pivot of 0 at the vertex's row, or when a filled or matched vertex
//      is left with no weight (every value dropped, or a matched vertex
//      whose triangle carries none); no weight is given in its place.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Operations/
//      TransferBoneWeights.cpp:37-107, 426-430, 499-550, 561-592, 597-617, 665-700, 737-766
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Public/Solvers/
//      LaplacianMatrixAssembly.h:905-967
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Solvers/
//      PrecomputedMeshWeightData.cpp:35-107
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Solvers/Internal/
//      QuadraticProgramming.cpp:59-256
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Operations/
//      SmoothBoneWeights.cpp:150-319, 397-506
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
//      ChaosClothAsset/TransferSkinWeightsNode.cpp:592, 603-607
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Public/
//      ChaosClothAsset/TransferSkinWeightsNode.h:14-172
//      Departs from those files in one step: the fixed vertices keep the
//      original's weights and stand as matched, where the node overwrites
//      every vertex; this project's rule, since overwriting the waistband
//      opens the line where the garment meets the body.
//   5. max_distances(sheet, fixed, cone_degrees) is, per vertex, its
//      distance along the sheet from the nearest fixed vertex times 2 *
//      sin(cone_degrees / 2), and 0 for a fixed vertex. It runs on the
//      simulation sheet with rule 12's fixed particles, its distance along
//      that sheet, not W's L. PieceNotFixed, index the piece's lowest
//      vertex, when a piece has no fixed vertex.
//      This project's rule: the source paints the map; here the cone is
//      the original's swing limit taken as a chord at each distance.
//   6. backstops(sheet, body, capsules) gives each vertex a backstop
//      distance and radius: the distance is the bind clearance from the
//      vertex to the body surface along its inward normal (minus its
//      normal); the radius is that of the capsule nearest that hit, the
//      distance from the hit to the capsule's segment less its radius; and
//      both are 0, no backstop, where no body surface lies within
//      kBackstopReach along that line. `capsules` are the bodies in the
//      model's space at the bind pose. This project's rule: the source
//      paints both maps.
//   7. tethers(sheet, kinematic) gives each vertex its tether record. A
//      kinematic island is a set of kinematic vertices connected through
//      edges between kinematic vertices. A dynamic vertex is tethered to
//      the closest kinematic vertex, by distance along the sheet over
//      paths that step onto no kinematic vertex but the one they end at,
//      of each island it can reach so, at most cloth::kMaxTethers of them, the
//      closest islands first, the slot's length that distance; ties go to
//      the lower vertex index. A kinematic vertex has none.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/ClothTetherData.cpp:57-663
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosCloth/Source/ChaosCloth/Public/ChaosCloth/ChaosClothConfig.h:201-219
//      The order of the slots and the tie rule are this project's.
//   8. reference_bone(parents, weights) is the deepest bone that is the
//      bone or an ancestor of every bone a weight is on, or none when no
//      weight is above 0. `parents` holds -1 for the root.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAsset/Source/ChaosClothAssetEngine/Private/ChaosClothAsset/
//      ClothEngineTools.cpp:214-283
//   9. render_binding(rendered, sheet, kinematic) gives each
//      rendered vertex of the garment, both layers, its binding record
//      (mesh_asset.hpp, rule 15). Precondition: the
//      sheet has at least one triangle; a sheet with none failed at rule 12
//      (SheetEmpty) before this rule runs.
//      a. its bone weights stay the mesh's own: the conversion writes no
//         weight of a rendered vertex. The skinned part of its blend (c)
//         is then the place the model's own skinning gives it, so a
//         vertex drawn at one place with a vertex of the body or the belt
//         stays there.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/
//         Private/ChaosClothAsset/TransferSkinWeightsNode.cpp:692-713 (weights go from the
//         simulation mesh to the render mesh only when the asset asks for it)
//         Not built: that transfer. The game's garments carry their own
//         weights;
//      b. its binding is the single-influence rule. The triangle is the
//         simulated one whose closest point is nearest the vertex, the
//         first of equals. With A, B, C its corners and N_A, N_B, N_C
//         their normals, the entry (x, y, z, w) of a point P puts P in
//         the triangle (A + w N_A, B + w N_B, C + w N_C): w is a real root
//         of det(A - P + w N_A, B - P + w N_B, C - P + w N_C) = 0, or
//         minus P's signed distance from the plane of that triangle at
//         w = 0 when P already lies in it. The determinant is a cubic in
//         w: a coefficient of w^3, then of w^2, then of w, whose magnitude
//         is at or under 1e-12 times the largest coefficient's is taken as
//         0, lowering the degree, and with every coefficient 0 the one
//         root is 0; each root of the closed-form solution is then refined
//         by two Newton steps on the cubic, a step whose derivative is 0
//         or whose quotient is not finite left out. The roots are tried in
//         order of magnitude, roots of equal magnitude in the order they
//         come: a cubic's three real roots as 2 sqrt(-q) cos((theta + 2 pi
//         k) / 3) - a / 3 for k = 0, 1, 2 (the trigonometric form, a, q
//         and theta of the monic cubic), a quadratic's two as u / c_2 then
//         c_0 / u with u = -(c_1 + s sqrt(c_1^2 - 4 c_2 c_0)) / 2, s = 1
//         when c_1 is at least 0 and -1 otherwise. One whose magnitude is
//         above three times P's distance to the triangle ABC is passed
//         over; x, y, z are the barycentrics of P's projection on the moved
//         triangle, z = 1 - x - y; the first root whose three lie within 0 to 1 is taken,
//         else the one whose three are nearest (0.5, 0.5, 0.5). When the
//         root taken does not give back P within 0.0001 (no other root is
//         tried), the entry is the barycentrics
//         of P's projection on ABC with w its signed distance along
//         ABC's normal. The position's entry is that of the vertex, the
//         normal's that of the vertex plus kBindingTipLength of its unit
//         normal, the tangent's that of the vertex plus kBindingTipLength
//         of its unit tangent: the source adds the unit vector in its own
//         unit, a centimetre, and a tip a metre out lies far off the
//         triangle, where its entry's barycentrics run to tens and the
//         direction rebuilt from it no longer follows the sheet;
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/Utils/
//         ClothingMeshUtils.cpp:293-325, 440-487, 678-826, 829-835, 968-1145
//         The source solves with the normals negated and hands rendering
//         negated normals; here both use the particle normals as stored,
//         the same arithmetic in one sign.
//      c. its blend, 0 simulated to 1 skinned, is the vertex-contribution
//         rule with the smooth transition, from the kinematic flags of the
//         triangle's particles: 1 when all three are kinematic, 0 when
//         none is, and otherwise the sum of the position barycentrics of
//         the kinematic ones, clamped to 0 to 1: a rendered vertex whose
//         closest point lies off its triangle has barycentrics outside 0
//         to 1, and the sum with them.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/Utils/
//         ClothingMeshUtils.cpp:1150-1203 (1186: the clamp)
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/
//         Public/ChaosClothAsset/SkinningBlendNode.h:12-57
//  10. fit_bodies(parents, bind, body, min_size) fits a capsule to each
//      bone large enough to hold one, from the body surface (the chain
//      bones' and the sway bones' geometry is out of it, "Terms"). A
//      vertex's dominant bone is the first, in its weights' order, of its
//      largest weight. A bone's size is the half diagonal of the box, in
//      the bone's space, of the vertices whose dominant bone it is;
//      walking the bones leaves first, a bone whose size is below
//      min_size adds it to its parent's; a bone whose size is above
//      min_size gets a body; a bone whose size equals min_size does
//      neither. A body's vertices are every vertex, once, of
//      every triangle with a vertex one of whose largest weights (ties
//      included) is on the bone or on a descendant reached from it
//      through bones with no body. The frame's z is the dominant
//      eigenvector of their covariance, by kPowerIterations power
//      iterations from (0, 0, 1), and (0, 0, 1) when the iterations end at
//      the zero vector (a zero covariance); its y is the unit part across z
//      of (1, 0, 0) when z's third component is above each other in
//      magnitude and of (0, 0, 1) otherwise, a tie included; its x is y
//      cross z. Their box in that frame
//      gives the centre (the box's) and half extents of at least
//      kBodyHalfExtentFloor. The capsule lies along x when x's half
//      extent is above both others, along y when y's is above both
//      others, and along z otherwise; the radius is the larger of the
//      other two half extents times kBodyFitScale and the length the half
//      extent along it times kBodyFitScale. `bind` holds each bone's bind
//      transform in model space, kClothTransformFloats floats a bone, three
//      rows of four. NoBody when no bone gets one.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Developer/PhysicsUtilities/Private/PhysicsAssetUtils.cpp:160-177,
//      325-350, 379-398, 646-718, 727-838, 865-892, 940-1004
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Developer/PhysicsUtilities/Private/SkinnedBoneTriangleCache.cpp:101-184
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Developer/PhysicsUtilities/Public/PhysicsAssetUtils.h:44-139
//      Omitted: the retry with a minimum size of 1 when no body is made
//      (PhysicsAssetUtils.cpp:622-635); a model with no body at its
//      authored size fails by name.
//      Omitted: the forced root body on the parent two first bodies share;
//      no model of the game reaches it: at the description's body_min_size
//      no second body shares the first body's parent on any of the six.
//      Omitted: the weld floor below which a size is not added to its
//      parent's; it lies far under the size of any bone of the game's
//      models, so none reaches it.
//      The minimum size and what counts as body geometry are this
//      project's: the source's default loses the feet and the pelvis of
//      the game's models, and the hair would size the head's body.
//  13. fit_under_garment(bodies, parents, bind, body, sheet, fixed,
//      collision_thickness), after rule 10 and before rule 14, gives each
//      body of `bodies` (rule 10's, for `parents`, `bind` and `body`), in
//      order, the largest capsule under the garment, then carries the ends
//      of its segment back out. Everything is at the bind pose in the
//      model's space: a body at the bind pose is its record with its centre
//      and axis taken into the model's space by its bone's `bind`
//      transform, the axis renormalized, as rule 6 takes its capsules. A
//      capsule tried is held in floats (BindCapsule) and every distance is
//      worked in double. H is collision_thickness; the moving particles
//      are those of `sheet` (every particle of the model's garments) that
//      `fixed` does not mark: the step never moves a fixed particle, so it
//      needs no clearance. D(c) is the least distance from a moving
//      particle to capsule c's segment, +infinity when there is none.
//      a. The offset. With R the body's fitted radius, an offset o, a
//         vector of the model's space, gives the body moved by o and
//         r(o) = min(R - |o|, D(the body moved by o) - H). The offsets
//         tried first are (i, j, k) * s with s = R / kUnderGarmentStepDivisor
//         and i, j, k each from -kUnderGarmentGridReach to
//         kUnderGarmentGridReach, visited i first, then j, then k, each
//         from its lowest; then kUnderGarmentRefinements times, with s
//         divided by kUnderGarmentStepDivisor again, the same visit of
//         b + (i, j, k) * s, b the best at the start of that pass. An offset with |o| above R is
//         passed over. The best is the one of largest r(o), of equal r(o)
//         the one of smaller |o|, then the one visited first. The radius
//         is max(kMinBodyRadius, r(best)). So a body no moving particle
//         comes near keeps its centre and its fitted radius. The record's
//         centre takes the best offset into the bone's space by the
//         inverse of the three-by-three part of the bone's `bind`
//         transform.
//      b. The ends, on the body as a gives it, with r its radius and a its
//         unit axis at the bind pose: the range [s_lo, s_hi] is that of
//         dot(p, a) over the positions p of the body's own vertices, those
//         rule 10 fits its bone to, and c and L are the centre and length
//         at the bind pose. The +a end first, then the -a end with the +a
//         end already moved, is moved outward along a by e: the bound is
//         b_+ = s_hi - r - (dot(c, a) + L / 2) for the +a end and
//         b_- = (dot(c, a) - L / 2) - r - s_lo for the -a end, so its
//         round tip does not pass the range on its side. When the bound is
//         not above 0, e is 0. A segment is clear when every moving
//         particle is at least r + H - kClearanceSlack from it: the
//         particle that set the radius in a lies at r + H exactly, and the
//         slack keeps rounding from deciding whether it stops an end it
//         does not come nearer to. When the segment with that end moved
//         by the bound is clear, e is the bound. Otherwise e is found by
//         bisection of [0, bound]: the midpoint replaces the low end when
//         the segment with the end moved by it is clear, and the high end
//         otherwise, until the interval is no longer than
//         kEndSearchTolerance; e is then the low end when it is clear
//         that way, and 0 otherwise. A segment with its +a end moved by
//         e_+ and its -a end by e_- has length L + e_+ + e_- and its
//         centre moved by (e_+ - e_-) / 2 along a. The record takes that
//         length, and its centre takes the move into the bone's space as
//         in a. Bone, axis, radius and the offset of a are kept.
//      This project's rule: the fitted shapes bound the skin, so a garment
//      lying on it would start inside them. The fitted segment is the
//      box's half extent, so a capsule thinned to sit under the garment
//      stops short of the joints unless its ends are carried back out.
//  14. bodies_in_reach(bodies, bind, sheet, max_distance, out), after rule
//      13 and last, keeps, in order, each body for which some particle's
//      distance at the bind pose to the body's surface (its distance to
//      the segment less the radius) is at most that particle's max
//      distance (rule 5). NoBody when it keeps none.
//      This project's rule: the hands and arms lie out of every garment's
//      reach at the bind pose, and with them colliding the walk spikes.
//  15. garment_constants(values) gives the constants a garment block states
//      (rig_text.hpp, the garment's block), stated on kGarmentStepSeconds,
//      in the cloth's terms (bw/cloth/cloth_asset.hpp, the constants):
//      gravity the block's with z negated, the description's space into
//      model space as for `cloth_wind`; damping 1 - (1 - VALUE)^(1 / (60 *
//      kGarmentStepSeconds)), the share lost per 1/60 s step that loses
//      VALUE over the garment's interval, worked in double precision; the
//      linear velocity scale the block's X, Y, Z kept per axis; the noise
//      slope and offset its SLOPE and OFFSET as written.
//  16. body_collider(body, draws, parents, bind, sheet, max_distance,
//      collision_thickness, out), after rule 14, makes the body-surface
//      collider (bw/cloth/bodies_asset.hpp, the collider) from `body`, the
//      body surface ("Terms"), whose triangle t comes from draw draws[t] of
//      the mesh. Precondition: each vertex of `body` that a triangle names
//      has weights that sum to 1 within 0.0001 (conversion.hpp fails a
//      model that breaks it, ClothInputInvalid).
//      a. The weld, per draw, in ascending draw order: the vertices the
//         draw's triangles name, in ascending vertex order, each joined to
//         the first collider vertex made earlier for the same draw within
//         kColliderWeldDistance of it, or made a new collider vertex with
//         its position and its influences: its slots of weight above 0 in
//         slot order, weights as they are, at most
//         cloth::kMaxColliderInfluences, the vertex format's four. Then the
//         draw's triangles, in their order, each corner replaced by its
//         collider vertex in the same order; a triangle that names one
//         collider vertex twice, or whose (B - A) x (C - A) at the bind
//         positions has length 0 in single precision, is dropped (the
//         bodies decoder refuses both).
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Developer/PhysicsUtilities/Private/PhysicsAssetUtils.cpp:1297-1479
//         (1343, 1356-1391: per section, first match, the first vertex's skin data; 1440-1455:
//         triangles in order, only repeated indices culled)
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Engine/Public/GPUSkinPublicDefs.h:12 (twelve influences)
//         Difference: the source moves the positions into its root bone's
//         reference space; here they stay in the model's space at the bind
//         pose, the space the step's skinning transforms carry
//         (bw/cloth/simulation.hpp). The source culls no triangle of area
//         0; here the decoder refuses one, so the weld drops it.
//      b. Twins. A triangle's normal is normalize((B - A) x (C - A)) at the
//         bind positions; its dominant bone the bone of largest summed
//         weight over its three corners' influences, the lowest-numbered
//         of equals; its outward direction o the unit vector from q to its
//         centroid, q the nearest point to the centroid on the segments
//         from the dominant bone's bind position (the translation of its
//         `bind` transform) to each child bone's, the first child in bone
//         order of equals, or the bone's bind position when it has no
//         child (o is 0 when the centroid is q). Two triangles are twins
//         when their normals' dot product is below 0 and each corner of
//         either lies within kTwinDistance of a corner of the other. In
//         triangle order, a triangle not yet paired is paired with its
//         lowest-numbered twin not yet paired; with n its normal and c = n
//         . normalize(o + o') over the pair, when |c| is at least
//         kTwinClearCosine the pair keeps the triangle whose normal looks
//         away from the bone, the first when c > 0 and the second
//         otherwise, and the other is dropped (c is 0 when o + o' has
//         length 0). A pair the outward test leaves is settled from its
//         neighbours: a face is resolved when it is kept and in no
//         unsettled pair (untwinned faces and the kept members). Corners
//         are one when their bind positions agree rounded to the
//         micrometre. For an unsettled pair (t, u), each member has its
//         own score: each resolved face sharing an edge with that member
//         counts +1 when it runs the edge in the direction opposite to
//         the member (a winding consistent with the member's) and -1
//         otherwise. The two do not share every edge, so neither score
//         follows from the other. t is kept and u dropped when t's score
//         is above 0 and u's is not; u is kept and t dropped when u's is
//         above 0 and t's is not; any other scores leave the pair. Pairs
//         are visited in their
//         order (that of their first triangle), each settled at once so
//         that later pairs count it, in rounds until a round settles none.
//         A pair still unsettled then drops both triangles: the collider
//         has a hole there, which only a capsule (rule 14) covers. No pair
//         keeps both members, so no kept triangle faces into the body
//         beside its twin. `out` counts the pairs settled each way.
//         This project's rule: the source's collider comes from a mesh
//         drawn once and keeps every triangle; the game draws much of its
//         body twice, opposite-wound, and of such a pair one face pushes
//         a particle out and the other pulls it in.
//      c. Reach: a triangle is kept when the distance at the bind pose
//         from some dynamic particle of `sheet` (max_distance at least
//         cloth::kKinematicMaxDistance) to the triangle's closest point is
//         at most that particle's max distance plus 1.5 *
//         collision_thickness. Then every vertex no kept triangle names is
//         dropped, the rest numbered in their order.
//         This project's rule, a declared exclusion: the source's collider
//         is every triangle of the mesh body. A triangle farther than the
//         bound at the bind pose is left out, so a limb that an animation
//         later brings to the cloth does not collide with it through the
//         body-surface rule (bw/cloth/simulation.hpp, step 7g); only a
//         capsule that rule 14 keeps on that limb still collides with it
//         (step 7f), and the hands and arms have none. With the hands and
//         arms in the collider they pushed the garment in the walk.
//      The collider's winding is the mesh's, whose (B - A) x (C - A) lies
//      on the side of the vertex normals, out of the body (conversion.hpp,
//      "Space"), for a triangle the game draws once; of a twin pair the
//      kept member is the one 16b judges outward, by the bone or by its
//      neighbours' winding. The step takes that side as outside.
//  17. collision_thicknesses(sheet, collider, collision_thickness), after
//      rule 16, gives each particle its collision thickness h
//      (bw/cloth/cloth_asset.hpp, the particle record): with s its bind
//      clearance from the collider, max(kMinCollisionThickness,
//      min(collision_thickness, s)), and collision_thickness when the
//      collider has no triangle. s is the distance at the bind pose from
//      the particle's position to the nearest point of the collider's
//      triangles, the lowest-numbered triangle of equals, signed positive
//      when the vector from that point to the particle has a dot product
//      of at least 0 with the point's normal: the triangle's normal
//      (16b) inside it; on an edge, the sum of the normals of the
//      triangles that have that edge; at a corner, the sum over the
//      triangles at that corner of each normal times the triangle's angle
//      there; corners whose bind positions agree when each coordinate is
//      rounded to the micrometre are one corner. Where s is under
//      kMinCollisionThickness (or negative) the particle starts inside its
//      own thickness. The same h sets the step's search radius (1.5 h),
//      its depth window (10 h) and its tangential falloff (h) for the
//      body-surface rule (bw/cloth/simulation.hpp, steps 6 and 7g); the
//      capsules (7f) keep the constants' collision_thickness.
//      This project's rule, in the place of the source's: the source's
//      body rule takes Height = the particle's painted thickness (0 by
//      default) + the collider's thickness (1 cm); here the collider's is 0
//      and each particle's is the constants' thickness capped at its rest
//      clearance, with the floor above.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//      PBDKinematicTriangleMeshCollisions.h:139-159
//
// Core guidelines read: I.1 (every input is an argument; nothing reads a
// file or a clock). Performance guidelines read: GDSA.2 (each step's order
// is fixed and stated).
namespace bw::content_converter {
inline constexpr float kLayerOffset = 0.002F;
inline constexpr float kWeldDistance = 0.001F;
inline constexpr float kTransferRadiusFraction = 0.05F;
inline constexpr float kTransferNormalDegrees = 30.0F;
inline constexpr float kWeightDropThreshold = 0.0001F;
inline constexpr std::uint32_t kSmoothingPasses = 10;
inline constexpr float kSmoothingStrength = 0.1F;
inline constexpr float kBackstopReach = 0.5F;
inline constexpr std::uint32_t kPowerIterations = 32;
// 0.5 of the source's centimetres.
inline constexpr float kBodyHalfExtentFloor = 0.005F;
inline constexpr float kBodyFitScale = 1.01F;
inline constexpr std::uint32_t kClothTransformFloats = 12;
// Rule 12.
inline constexpr float kMinSheetSpacing = 0.03F;
inline constexpr std::uint32_t kProfileStepsPerSpacing = 8;
inline constexpr float kRayEndInset = 0.0005F;
inline constexpr std::uint32_t kExtentDirections = 720;
inline constexpr std::uint32_t kMinClosedColumns = 3;
inline constexpr float kMinRowSpacingFraction = 0.25F;
// Rule 9b: the source's unit normal and tangent, one of its centimetres.
inline constexpr float kBindingTipLength = 0.01F;
// Spacings of detour along W.
inline constexpr float kFoldDetour = 5.0F;
inline constexpr std::uint32_t kMinSheetPieceTriangles = 3;
inline constexpr float kFixedSpacingFraction = 0.5F;
// Rule 13.
inline constexpr float kMinBodyRadius = 0.005F;
inline constexpr std::int32_t kUnderGarmentGridReach = 4;
inline constexpr double kUnderGarmentStepDivisor = 4.0;
inline constexpr std::uint32_t kUnderGarmentRefinements = 2;
// Metres.
inline constexpr double kEndSearchTolerance = 0.0001;
// Rule 13b: a hundredth of a millimetre, far above the arithmetic's rounding
// and far under the collision thickness.
inline constexpr double kClearanceSlack = 0.00001;
// The garment's values (conversion.hpp, "Cloth and bodies"; rig_text.hpp,
// the garment's block): the interval they are stated on, the game's chain
// step.
inline constexpr float kGarmentStepSeconds = 1.0F / 30.0F;

// Rule 16a: the source's 0.00002 centimetres.
inline constexpr double kColliderWeldDistance = 2.0e-7;
// Rule 16b.
inline constexpr float kTwinDistance = 0.001F;
inline constexpr float kTwinClearCosine = 0.2F;
// Rule 17.
inline constexpr float kMinCollisionThickness = 0.0005F;

// Rule 15: a garment block's values as written, and the constants they give.
struct GarmentValues {
  std::array<float, 3> gravity{};
  float damping{};
  std::array<float, 3> world_damping{};
  float noise_slope{};
  float noise_offset{};
};
struct GarmentConstants {
  std::array<float, 3> gravity{};
  float damping{};
  std::array<float, 3> linear_velocity_scale{};
  float linear_velocity_noise_slope{};
  float linear_velocity_noise_offset{};
};

struct SurfaceWeights {
  std::array<std::uint32_t, cloth::kMaxParticleInfluences> bones{};
  std::array<float, cloth::kMaxParticleInfluences> weights{};
};

struct Surface {
  std::vector<std::array<float, 3>> positions{};
  std::vector<std::array<float, 3>> normals{};
  std::vector<SurfaceWeights> weights{};
  std::vector<std::array<std::uint32_t, 3>> triangles{};
};

// A line: a point and a unit direction.
struct BodyAxis {
  std::array<float, 3> point{};
  std::array<float, 3> direction{0.0F, 1.0F, 0.0F};
};

// A capsule in the model's space (rule 6).
struct BindCapsule {
  std::array<float, 3> centre{};
  std::array<float, 3> axis{};
  float radius{};
  float length{};
};

struct Backstop {
  float distance{};
  float radius{};
};

// One rendered vertex (rule 9): position, unit normal, unit tangent.
struct RenderedVertex {
  std::array<float, 3> position{};
  std::array<float, 3> normal{};
  std::array<float, 3> tangent{};
};

struct RenderedBinding {
  geometry::MeshClothBindingRecord binding{};
};

enum class ClothConversionError : std::uint8_t {
  None,
  // Rule 4.
  PieceUnmatched,
  // Rule 5.
  PieceNotFixed,
  // Rules 10 and 14.
  NoBody,
  // Rule 12.
  SheetEmpty,
  // Rule 4.
  WeightsUnsolved,
};

// The simulation sheet (rule 12): its surface and, per particle, its L and
// whether it is fixed.
struct SimulationSheet {
  Surface surface{};
  std::vector<float> distances{};
  std::vector<bool> fixed{};
};

struct ClothConversionFailure {
  ClothConversionError error{ClothConversionError::None};
  // The piece's lowest vertex, the vertex concerned (WeightsUnsolved), or
  // 0.
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == ClothConversionError::None; }
};

[[nodiscard]] Surface one_layer(const Surface& garment, const BodyAxis& axis);

[[nodiscard]] Surface weld_sheet(const Surface& sheet);

// Precondition: every bone a weight of `sheet` is on is below sway.size().
[[nodiscard]] std::vector<bool> fixed_vertices(const Surface& sheet, std::span<const bool> sway);

// Precondition: fixed holds one flag a vertex of `sheet`.
[[nodiscard]] std::vector<float> distances_from_fixed(const Surface& sheet,
                                                      std::span<const bool> fixed);

// Precondition: distances holds one entry a vertex of `sheet`.
[[nodiscard]] ClothConversionFailure
simulation_sheet(const Surface& sheet, std::span<const float> distances, SimulationSheet& out);

// Precondition: fixed holds one flag a vertex of `sheet`.
[[nodiscard]] ClothConversionFailure sheet_weights(const Surface& sheet,
                                                   std::span<const bool> fixed, const Surface& body,
                                                   std::vector<SurfaceWeights>& out);

[[nodiscard]] ClothConversionFailure max_distances(const Surface& sheet,
                                                   std::span<const bool> fixed, float cone_degrees,
                                                   std::vector<float>& out);

[[nodiscard]] std::vector<Backstop> backstops(const Surface& sheet, const Surface& body,
                                              std::span<const BindCapsule> capsules);

[[nodiscard]] std::vector<cloth::ClothTetherRecord> tethers(const Surface& sheet,
                                                            std::span<const bool> kinematic);

// Precondition: every bone a weight is on is below parents.size().
[[nodiscard]] std::optional<std::uint32_t> reference_bone(std::span<const std::int32_t> parents,
                                                          std::span<const SurfaceWeights> weights);

// Preconditions: kinematic holds one entry a vertex of `sheet`; `sheet`
// has at least one triangle (rule 12 fails a sheet with none as
// SheetEmpty).
[[nodiscard]] std::vector<RenderedBinding> render_binding(std::span<const RenderedVertex> rendered,
                                                          const Surface& sheet,
                                                          std::span<const bool> kinematic);

// Preconditions: bind holds kClothTransformFloats floats a bone of
// parents, each transform invertible; every bone a weight of `body` is on
// is below parents.size().
[[nodiscard]] ClothConversionFailure fit_bodies(std::span<const std::int32_t> parents,
                                                std::span<const float> bind, const Surface& body,
                                                float min_size,
                                                std::vector<cloth::BodyRecord>& out);

// Preconditions: `bodies` is fit_bodies' output for `parents`, `bind` and
// `body`; bind holds kClothTransformFloats floats a bone of parents, each
// transform invertible; fixed holds one flag a vertex of `sheet`.
[[nodiscard]] std::vector<cloth::BodyRecord>
fit_under_garment(std::span<const cloth::BodyRecord> bodies, std::span<const std::int32_t> parents,
                  std::span<const float> bind, const Surface& body, const Surface& sheet,
                  std::span<const bool> fixed, float collision_thickness);

// Preconditions: bind holds kClothTransformFloats floats a bone, for every
// bone a body names; max_distance holds one entry a vertex of `sheet`.
[[nodiscard]] ClothConversionFailure bodies_in_reach(std::span<const cloth::BodyRecord> bodies,
                                                     std::span<const float> bind,
                                                     const Surface& sheet,
                                                     std::span<const float> max_distance,
                                                     std::vector<cloth::BodyRecord>& out);

[[nodiscard]] GarmentConstants garment_constants(const GarmentValues& values) noexcept;

// The body-surface collider (rule 16) in the bodies asset's records, and
// how its twin pairs were settled (16b): by the outward test, by
// propagation, or dropped whole.
struct ColliderSurface {
  std::vector<cloth::ColliderVertexRecord> vertices{};
  std::vector<cloth::ColliderTriangleRecord> triangles{};
  std::uint32_t pairs_outward{};
  std::uint32_t pairs_propagated{};
  std::uint32_t pairs_dropped{};
};

// Preconditions: draws holds one entry a triangle of `body`; bind holds
// kClothTransformFloats floats a bone of parents; every bone a weight of
// `body` is on is below parents.size(); max_distance holds one entry a
// vertex of `sheet`; the precondition of rule 16 on the weights.
void body_collider(const Surface& body, std::span<const std::uint32_t> draws,
                   std::span<const std::int32_t> parents, std::span<const float> bind,
                   const Surface& sheet, std::span<const float> max_distance,
                   float collision_thickness, ColliderSurface& out);

[[nodiscard]] std::vector<float> collision_thicknesses(const Surface& sheet,
                                                       const ColliderSurface& collider,
                                                       float collision_thickness);

} // namespace bw::content_converter

#endif

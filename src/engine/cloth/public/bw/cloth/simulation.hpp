#ifndef BW_CLOTH_SIMULATION_HPP
#define BW_CLOTH_SIMULATION_HPP

#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: one character's cloth, stepped (docs/architecture/
// cloth.md, invariants 1 to 6): the state a character keeps, its
// construction from a decoded cloth asset, and the step, a function of the
// state, the cloth and bodies assets and the step's input alone. It reads
// no clock and touches no device; the scene owns the state and calls the
// step after the character's pose is evaluated
// (bw/rendering/model_scene.hpp, contract 1c).
//
// Units are metres, seconds and kilograms; y up. A transform is
// kTransformFloats floats, three rows of four, row r at floats 4r to
// 4r + 3: a position p becomes (dot(row0, (p, 1)), dot(row1, (p, 1)),
// dot(row2, (p, 1))) and a direction is taken by the three leading floats
// of each row; the form animation publishes (bw/animation/pose.hpp).
// The simulation space has the world's axes and its origin at the
// character's world position at the last step. A particle's animated
// position and normal are its bind position and bind normal skinned by its
// bone weights: the sum over its slots of weight times the slot bone's
// skinning transform applied to the bind position (to the bind normal as a
// direction, then normalized), taken into the simulation space. A collider
// vertex's position (bodies_asset.hpp) is its bind position skinned the
// same way by its influences.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
// ChaosClothingSimulationMesh.cpp:213-217
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
// ChaosClothingSimulationCloth.cpp:1039
//
// Contract, the state.
//   1. make_cloth_state(asset, bodies) builds a character's state once, in
//      this order:
//      a. inverse masses: each particle's mass is the sum, over the
//         triangles it is a corner of, of a third of the triangle's area at
//         the bind positions, times density, raised to min_particle_mass
//         when below it; its inverse mass is 1 over that, and 0 for a
//         kinematic particle (cloth_asset.hpp, is_kinematic);
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothingSimulationSolver.cpp:1409-1437, 1456-1466
//      b. edges: the triangles in table order, each one's corner pairs in
//         the order (0, 1), (1, 2), (2, 0); an edge is kept at its first
//         appearance, lower particle index first, with its length at the
//         bind positions as its rest length; an edge whose two particles
//         are both kinematic is dropped;
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//         PBDSpringConstraintsBase.h:97-151
//      c. bending elements: one for each edge, in the order of b's first
//         appearances (both-kinematic edges included), that a second
//         triangle shares: particles (e0, e1, a, b), e0 and e1 the edge in
//         the first triangle's winding, a the first triangle's third
//         corner, b the second's; an edge shared by more than two
//         triangles takes its first two. Its rest angle is its angle phi
//         (contract, the step, 7b) at the bind positions. An element whose
//         only dynamic particle is e0 or e1 (the other end of the hinge
//         and both third corners kinematic) is dropped. This project's
//         rule: the source keeps such an element, trimming only one with
//         no dynamic particle (PBDBendingConstraintsBase.h:362), and
//         applies its correction with no safeguard for that particle
//         (PBDBendingConstraints.cpp:133-147). Measured on the game's PW1
//         skirt in its dash, the angle's gradient at that particle is
//         about 0.018 rad/m, so a correction of 0.074 rad moved it 4 m in
//         one iteration, and the later rules of the same iteration read
//         the displaced place before max distance runs;
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//         PBDBendingConstraintsBase.h:243-337, 356-369
//      d. area springs: one per triangle, in table order, its corners
//         rotated so that the first is the corner whose foot on the
//         opposite edge (7c) is nearest 0.5 at the bind positions, the
//         first of equals; its rest length is 7c's |d| at the bind
//         positions.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//         PBDAxialSpringConstraintsBase.h:111-234
//      e. the body contacts: per particle, an empty contact memory of at
//         most kMaxBodyContacts triangles (step 6), and the collider's
//         positions, previous positions and velocities, one a collider
//         vertex of `bodies`, and a box per collider triangle (step 6).
//      The orders in b to d are this project's: the step's result depends
//      on them, and stating one makes it reproducible. A new state is not
//      started: its first step is step 1's reset.
//      Preconditions: `asset` and `bodies` came from decodes that returned
//      None.
//
// Contract, the step.
//   2. iterations_for(dt, constants) is clamp(round(60 * dt *
//      constants.iterations), 1, constants.max_iterations), rounding half
//      away from zero. Precondition: the constants are a decoded asset's
//      (cloth_asset.hpp, rule 10), so max_iterations is at least 1.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/SoftsEvolution.cpp:406-426
//   3. step(state, asset, bodies, input, out) advances the state by one
//      step of input.dt and writes `out`, in this order. dt below is the
//      smoothed dt of 3.1, and every transform is taken into the
//      simulation space.
//      1. Smoothed dt = previous + (input.dt - previous) * 0.03; on a
//         state's first step and on a reset it is input.dt. The animated
//         positions and normals and the collider's positions are computed
//         (above). On the first step or when input.reset is set: X = the
//         animated positions, V = 0, the previous animated positions,
//         reference-bone transform, body transforms and collider positions
//         become this step's, every contact memory is emptied, the origin
//         becomes the
//         character's world position, `out` is written by 9, and the step
//         returns. A particle whose skinned normal sums to 0 takes its
//         bind normal under input.model_to_world as its animated normal.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosClothAsset/Source/ChaosClothAssetEngine/Private/ChaosClothAsset/
//         ClothSimulationProxy.cpp:47, 597-600
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothingSimulationSolver.cpp:643-662
//      2. Reference bone (constants.reference_bone, in world space by
//         input.bone_model and input.model_to_world): the part of its
//         translation and rotation since the last step that is not
//         applied, along each world axis a (1 - linear_velocity_scale[a]
//         * s) of the translation, s = linear_velocity_noise_slope *
//         input.noise + linear_velocity_noise_offset, and (1 -
//         angular_velocity_scale) of the rotation, is applied rigidly to X,
//         to V (its rotation only), to the previous animated positions, to
//         the previous body transforms and to the previous collider
//         positions. In this order: the stored
//         values are first translated to the new origin, the character's
//         world position; then each stored point x becomes
//           t_prev + c (.) (t_now - t_prev) + R * (x - t_prev),
//         c the vector of (1 - linear_velocity_scale[a] * s) and (.) the
//         product axis by axis, t_prev and t_now the reference bone's
//         previous and current positions and R its rotation since the last
//         step with its angle, taken in 0 to pi, times (1 -
//         angular_velocity_scale): the rotation is about the bone's
//         previous position. V is turned by R. The
//         animated velocity of each particle is (animated position -
//         previous animated position) / dt.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothingSimulationSolver.cpp:1129-1357 (1169-1179, 1313-1320: the delta is
//         applied about the old reference transform), 1695-1925
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothingSimulationCloth.cpp:1101-1173
//         The linear scale is a vector applied in world axes, the source's
//         World space (ChaosClothingSimulationSolver.cpp:1184-1199); the
//         noise factor is the game's: its chain scales the movement a node
//         follows per axis by the same world damping times 0.7 * noise +
//         0.5, with the noise of the chains (bw/animation/controls.hpp,
//         contract 5), and the scene supplies it (bw/rendering/
//         model_scene.hpp, contract 1c). Difference: the game scales the
//         movement of the chain's root; here the reference bone's.
//      3. n = iterations_for(dt, constants).
//         Not built: substeps above 1 (ChaosClothingSimulationSolver.cpp:
//         2010-2047). In scratch runs 2 and 4 substeps cleared a boot
//         crossing on one garment in the frames looked at, at 2 and 4 times
//         the cost; the source's per-substep collider update was not read.
//         The converter writes 1 for every garment (cloth_asset.hpp, the
//         constants); constants.substeps is a precondition below.
//      4. The bodies at their transforms of this step (input.bone_model
//         under input.model_to_world); each collider vertex's velocity is
//         (its position - its previous position) / dt. Each kinematic
//         particle: P = its animated position, V = its animated velocity.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothingSimulationSolver.cpp:330-336, 338-355
//      5. Each dynamic particle: a = gravity - w x (w x (X - r)), r the
//         reference bone's position and w its whole rotation since the
//         last step as an axis times its angle, over dt. Wind, per
//         triangle with a dynamic corner: N = (X2 - X0) x (X1 - X0),
//         2A = |N|, n = N / |N|, v = input.wind + the constants' wind (the
//         cloth's own, world axes, unrotated) - the mean of the three
//         corners' V, and
//           F = (air_density / 4) * 2A * ((drag - lift) * (v . n) * v
//               + lift * |v|^2 * n)
//         for v . n >= 0, and for v . n < 0
//           F = (air_density / 4) * 2A * ((lift - drag) * (v . n) * v
//               - lift * |v|^2 * n);
//         each dynamic corner's a += its inverse mass * F (the whole F to
//         each corner). A triangle of area 0 adds nothing.
//         Then V += a * dt; P = X + V * D with D = ((1 - d)^(60 dt) - 1) /
//         (60 ln(1 - d)), d = damping, and D = dt when d is 0 (the
//         formula's limit); V *= (1 - d)^(60 dt).
//         Not built: local damping (ChaosClothConfig.h:289-298). The
//         constants (cloth_asset.hpp) have no field for it, so the
//         converter writes it for no garment and no cooked cloth reaches
//         it. The point wind model, as the wind here is one velocity a
//         step, the scene's wind and the cloth's own; a cloth's wind given
//         in another space than the world's (the default). The velocity
//         and acceleration clamps and the Newton solve (SoftsEvolution.cpp:
//         16, 451): the constants have no field for them, so the converter
//         turns them on for no garment and no cooked cloth reaches them.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/SoftsEvolution.cpp:60-98,
//         428-639
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/SoftsExternalForces.h:61-65
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/VelocityField.h:228-260
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/VelocityField.cpp:27-195,
//         668-806 (180-194: the field's velocity is the cloth's own wind plus the world's)
//      6. Body contacts, each dynamic particle, from X as step 2 left it:
//         each triangle its memory holds ages by dt, and one older than
//         kBodyContactMaxSeconds is forgotten. The collider's triangles
//         whose closest point to X is within 1.5 * h, h the particle's
//         collision_thickness (cloth_asset.hpp, the particle record; the
//         collider's own thickness is 0), are found, the nearest first,
//         and of more than kMaxBodyContacts the nearest kMaxBodyContacts
//         are kept. When none is found the particle has no contact this
//         step and its memory stays as it is. Otherwise each found
//         triangle the memory does not hold enters it with age 0 (one it
//         holds keeps its age), the memory is ordered by age, youngest
//         first, and of more than kMaxBodyContacts the first
//         kMaxBodyContacts are kept; they are the particle's contacts this
//         step, in that order. Ties, of distance and of age, go to the
//         lower triangle index: this project's rule, as the source leaves
//         the order of equals to its hash and map. Each collider triangle
//         is tested against each dynamic particle in index order; a
//         particle outside the triangle's box at this step's positions,
//         grown by the largest 1.5 * h of a dynamic particle and 0.0001 m
//         (far above the distance's rounding), is passed over without the
//         distance, as no particle there is within its own 1.5 * h, so the
//         triangles found are those the test of every triangle finds. The
//         search sorts and allocates nothing; the boxes are sized when the
//         state is made. A triangle whose (B - A) x (C - A) has length 0 at
//         this step's collider positions (collapsed by the pose) is found
//         by no particle.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
//         PBDKinematicTriangleMeshCollisions.cpp:44-141
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/TriangleMesh.cpp:1805-1850
//         The source runs this search with the initial guess's inits, as
//         here before the tethers; it reads X, not P, so its place among
//         the rules of P changes nothing. Omitted: the source's spatial
//         hash, which finds the same triangles.
//         Then each bending element is marked buckled from X: when pi -
//         |phi| < buckling_ratio * (pi - |rest angle|). Then the tethers,
//         once:
//         a dynamic particle farther than length * tether_scale from the
//         kinematic particle of a tether is moved toward it along the line
//         between them to that distance, by k of the excess, k the
//         stiffness of 7 for v = tether_stiffness with e = dt * 120 (one
//         iteration); the kinematic end does not move, and a particle within
//         the distance does not move.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/ClothTetherData.cpp:57-663
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//         PBDLongRangeConstraintsBase.h:97-110
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothConstraints.cpp:1613-1614
//      7. n times, in this order. A rule whose direction is not defined
//         (an edge or a tangential move of length 0, a zero cross
//         product, weights that sum to 0, a particle on a body's
//         segment, an area spring whose edge from corner 2 to corner 3
//         has length 0, |P3 - P2| = 0, where 7c's b is not defined) moves
//         nothing. Each rule of stiffness value v
//         corrects
//         by k = 1 - (1 - f)^e, f = (1000^v - 1) / 999 and e = dt * 120 /
//         constants.iterations (the configured count, not n), so v = 1 is
//         a full projection. w is a particle's inverse mass.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/PBDStiffness.h:115-162
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//         ChaosClothConstraints.cpp:200-221
//         a. Edge springs, edge_stiffness: with u = (P1 - P2) / |P1 - P2|,
//            delta = k (|P1 - P2| - rest) u / (w1 + w2); P1 -= w1 delta,
//            P2 += w2 delta.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//            PBDSpringConstraintsBase.h:97-151
//         b. Bending elements, bending_stiffness, or buckling_stiffness for
//            a buckled element: with particles 1 to 4 the element's (e0,
//            e1, a, b), c1 = (P1 - P3) x (P2 - P3), c2 = (P2 - P4) x (P1 -
//            P4) and l1, l2 their lengths. The angle, read here, by the
//            rest angle (1c) and by the buckled mark (6): n1 = c1 / l1 and
//            n2 = c2 / l2, each 0 when its |c|^2 is below 1e-16 m^4; e =
//            normalize(P2 - P1), 0 when |P2 - P1|^2 is below 1e-12 m^2;
//            phi = atan2(s, c) with c = clamp(n1 . n2, -1, 1) and s =
//            clamp((n2 x n1) . e, -1, 1). A wing below its floor gives c
//            and s of magnitude 0, and an edge below its floor gives s of
//            magnitude 0; phi is then 0 or of magnitude pi, by the signs
//            atan2 reads, zeros' signs included. The
//            gradients, built apart: n1 = c1 / l1 and n2
//            = c2 / l2, each 0 when its l is at or below 1e-12 m^2, e as
//            above, c and s from these, g1 = (c (e x n2) - s n2) / l1 and
//            g2 = (c (n1 x e) - s n1) / l2 (0 at or below the same floor),
//            D13 = (P2 - P3) x g1, D23 = g1 x (P1 - P3), D24 = (P1 - P4) x
//            g2, D14 = g2 x (P2 - P4), the gradients G1 = D13 + D14, G2 =
//            D23 + D24, G3 = -D13 - D23, G4 = -D14 - D24 (all 0 when either
//            wing is at or below the floor); S = clamp(k (phi - rest), -pi
//            /4, pi/4) / sum(w_i |G_i|^2) and P_i -= S w_i G_i. An element
//            whose sum is at or below 1e-4 / (kg m^2) moves nothing. The
//            source's floors are 1e-8 in centimetres with inverse masses in
//            1/kg, as here: the normals' |c|^2, an area squared, 1e-8 cm^4
//            = 1e-16 m^4; the edge's squared length 1e-8 cm^2 = 1e-12 m^2;
//            l1 and l2, areas, 1e-8 cm^2 = 1e-12 m^2; w |G|^2 is 1 / (mass
//            length^2), 1e-8 / (kg cm^2) = 1e-4 / (kg m^2).
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//            PBDBendingConstraintsBase.h:243-337 (255-261 the sum and its
//            division, 264-274 the angle's normalizes, 300-305 the floor,
//            307-337 the gradients' normalize and divisions)
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Core/Public/Math/Vector.h:2058-2072 (a
//            normalize is 0 below a squared length of 1e-8)
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//            ChaosClothingSimulationSolver.cpp:1094-1109 (the source's mass
//            in kg)
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
//            PBDBendingConstraints.cpp:133-147
//         c. Area springs, area_stiffness: with the spring's corners 1 to
//            3, b = clamp(((P3 - P2) . (P3 - P1)) / |P3 - P2|^2, 0, 1),
//            d = P1 - (P3 + b (P2 - P3)), delta = k (|d| - rest) d / |d| /
//            (w3 (1 - b) + w2 b + w1), m = 2 / (max(b, 1 - b) + 1);
//            P1 -= m w1 delta, P2 += m w2 b delta, P3 += m w3 (1 - b)
//            delta.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//            PBDAxialSpringConstraintsBase.h:111-234
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
//            PBDAxialSpringConstraints.cpp:79-98
//         d. Max distance: a dynamic particle farther than its max
//            distance from its animated position is put on the sphere of
//            that radius about it, along the line from it.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//            PBDSphericalConstraint.h:123-140
//         e. Backstop: for a dynamic particle whose backstop radius r is
//            above 0, with A its animated position, N its animated normal
//            and b its backstop distance, the sphere's centre is C = A -
//            (r + b) N; a particle nearer C than r is put on the sphere
//            along the line from C to it, and one at C itself is put at
//            A - b N.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//            PBDSphericalConstraint.h:365-379
//         f. Collision, every dynamic particle against every body, in
//            table order: phi is the particle's distance from the body's
//            segment less its radius and n the unit direction from the
//            segment's nearest point to the particle; with penetration =
//            collision_thickness - phi above 0, P += penetration n; then
//            with t the part across n of (P - X) - the body's movement at
//            P, after the push, over the step (P less the body's previous
//            transform applied to P taken into the body's current space),
//            P -= min(penetration * friction, |t|) t / |t|. The
//            collision_thickness here is the constants'.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
//            PBDSoftBodyCollisionConstraint.cpp:57-71 (the collider's velocity at P), 548-660
//            Not built: the continuous test (PBDSoftBodyCollisionConstraint
//            .cpp:259, 468, 1510); a scratch build of it left more
//            particles under the skin, by a cause not located.
//            One-sided and tapered capsules, as every body here is a
//            capsule of one radius.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//            ChaosClothingSimulationCollider.cpp:558-609 (every body of the named physics asset)
//         g. Body surface, each dynamic particle with contacts this step
//            (6), each contact in order, on the live P: with h the
//            particle's collision_thickness, A, B, C the triangle's
//            collider positions, N = normalize((B - A) x (C - A)) (the
//            mesh's winding, out of the body for a triangle drawn once;
//            of a twin pair the converter keeps only the member it judges
//            outward and drops both where it cannot:
//            bw/content_converter/cloth_conversion.hpp, rule 16b), c the
//            triangle's closest point to P with
//            barycentrics b, D = P - c and d = D . N: nothing when d >= h
//            or d < -10 h; else with f = 1 - |D - d N| / max(h,
//            0.000001), nothing when f <= 0; else with delta = h - d, P +=
//            f delta N; then, friction above 0, with V_c the collider
//            velocities blended by b and r the part across N of (P - X) -
//            V_c dt, P -= min(delta * friction, |r|) r / |r|, and nothing
//            when |r| is below 1e-10. Up to kMaxBodyContacts contacts act
//            in turn, each on P as the last left it. A contact whose
//            triangle has (B - A) x (C - A) of length 0 at this step's
//            positions has no N and gives nothing, neither push nor
//            friction: step 7's rule for an undefined direction.
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
//            PBDKinematicTriangleMeshCollisions.cpp:376-443
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/
//            PBDKinematicTriangleMeshCollisions.h:115, 139-159
//            Source: Unreal Engine, f45729c0b6f0,
//            Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//            ChaosClothConstraints.cpp:1524-1537 (every iteration, after the bodies)
//            The source's epsilons, 1e-4 and 1e-8 in its centimetres, are
//            taken into metres. The source negates its cross product for its
//            winding; the collider's winding here is the mesh's. The
//            friction is the constants' one value, as the source's default
//            for both rules is 0.8.
//         Not built: anim drive after the backstop (ChaosClothConfig.h:
//         382-400; PBDAnimDriveConstraint.h:197-215) and self collision
//         after the bodies (ChaosClothConfig.h:242; SimulationDefaultConfigNode
//         .cpp:20-84): the constants (cloth_asset.hpp) have no field for
//         either, so the converter turns them on for no garment and no
//         cooked cloth reaches them.
//      8. Every particle: V = (P - X) / dt, X = P. The previous animated
//         positions, reference-bone transform, body transforms and
//         collider positions become this step's.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/SoftsEvolution.cpp:133-148
//      9. `out`: one particle after another, kParticleOutputFloats floats
//         each, its position in model space then its unit normal in model
//         space. The normal of a particle, kinematic ones included, is the
//         normalized sum of the unit normals of its triangles at X, each
//         normalize((X1 - X0) x (X2 - X0)) in the triangle's winding, with
//         no area or angle weight; a particle whose sum is 0 takes its
//         animated normal.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/TriangleMesh.cpp:442-446, 484-537
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Plugins/ChaosClothAsset/Source/ChaosClothAssetEngine/Private/ChaosClothAsset/
//         ClothSimulationProxy.cpp:925-926, 972-983 (the source hands these
//         over in the reference bone's space; model space here is the same
//         data in the frame the dispatch reads)
//      Preconditions: input.dt is above 0; input.skinning and
//      input.bone_model hold kTransformFloats floats for every bone the
//      particles' weights, the bodies and the collider's influences name
//      and for the reference bone;
//      input.model_to_world and every input.bone_model transform are
//      rigid; input.noise is within 0 to 1; constants.substeps is 1; `out` holds
//      particle_count * kParticleOutputFloats floats; `state` came from
//      make_cloth_state of the same `asset` and `bodies`. `out` is
//      written by 9 and never read: a step's working values live in the
//      state.
//
// The steps of the source left out sit beside the steps above as "Not
// built" notes, each with why the game does not reach it. Beside the step
// as a whole:
//   Omitted: the source's other paths a fixed, single-detail-level
//   character never reaches: detail level transitions, teleport modes,
//   several and shared configurations, accessory meshes, external
//   collision, complex colliders, buoyancy, solver fields, cache playback,
//   dynamic substepping, the extreme-deformation reset, morph-target
//   positions, local-space simulation, the quasistatic guess,
//   cloth-to-cloth springs, rest-length morphs, planar constraints for
//   simple shapes and skinned-triangle colliders.
//
// Core guidelines read: I.1 (every input of a step is an argument: no
// clock, no global wind). Performance guidelines read: GDSA.2 (one fixed
// order of operations a step), MEM.9 (the state is sized at construction;
// a step allocates nothing).
namespace bw::cloth {
inline constexpr std::uint32_t kTransformFloats = 12;
// A particle's output: position then normal.
inline constexpr std::uint32_t kParticleOutputFloats = 6;
// The weight of the new dt in the smoothed dt (step 1).
inline constexpr float kDtSmoothing = 0.03F;
// Step 6: the contacts a particle holds, and how long an unfound triangle
// is remembered, seconds.
inline constexpr std::uint32_t kMaxBodyContacts = 3;
inline constexpr float kBodyContactMaxSeconds = 0.1F;

struct ClothEdge {
  std::uint32_t first{};
  std::uint32_t second{};
  float rest_length{};
};

struct ClothBendingElement {
  // e0, e1, a, b (contract 1c).
  std::array<std::uint32_t, 4> particles{};
  float rest_angle{};
};

struct ClothAreaSpring {
  // Rotated as contract 1d states.
  std::array<std::uint32_t, 3> particles{};
  float rest_length{};
};

// A particle's contact memory (step 6): `remembered` triangles of the
// collider with their ages, youngest first, and how many of them are its
// contacts this step (all of them, or 0 when the step's search found none).
struct ClothBodyContacts {
  std::array<std::uint32_t, kMaxBodyContacts> triangles{};
  std::array<float, kMaxBodyContacts> ages{};
  std::uint32_t remembered{};
  std::uint32_t active{};
};

// One character's cloth. Built by make_cloth_state; the step writes it.
struct ClothState {
  // Contract 1, made once.
  std::vector<float> inverse_mass{};
  std::vector<ClothEdge> edges{};
  std::vector<ClothBendingElement> bending{};
  std::vector<ClothAreaSpring> area{};
  // Per particle, in the simulation space.
  std::vector<std::array<float, 3>> positions{};
  std::vector<std::array<float, 3>> velocities{};
  std::vector<std::array<float, 3>> previous_animated{};
  // The reference bone's and each body's transform at the last step.
  std::array<float, kTransformFloats> previous_reference{};
  std::vector<std::array<float, kTransformFloats>> previous_bodies{};
  // The character's world position at the last step: the origin.
  std::array<float, 3> origin{};
  float smoothed_dt{};
  bool started{};
  // A step's working values, one a particle, sized by make_cloth_state;
  // what they hold between steps is not promised.
  std::vector<std::array<float, 3>> predicted{};
  std::vector<std::array<float, 3>> acceleration{};
  std::vector<std::array<float, 3>> animated{};
  std::vector<std::array<float, 3>> animated_normals{};
  // One a bending element: buckled this step (step 6).
  std::vector<std::uint8_t> buckled{};
  // Contract 1e. Per particle, its body contacts (step 6), kept between
  // steps; the collider's positions this step and last (the last carried
  // by step 2) and its velocities, one a collider vertex, in the
  // simulation space.
  std::vector<ClothBodyContacts> body_contacts{};
  std::vector<std::array<float, 3>> collider_positions{};
  std::vector<std::array<float, 3>> previous_collider{};
  std::vector<std::array<float, 3>> collider_velocities{};
  // A step's working value, one a collider triangle: its box this step
  // (lowest x, y, z then highest), grown as step 6 states.
  std::vector<std::array<float, 6>> collider_bounds{};
  // Each body's transform this step, in the simulation space.
  std::vector<std::array<float, kTransformFloats>> bodies{};
};

// What a step reads. Observers for the call.
struct ClothStepInput {
  float dt{};
  // Skinning transforms (model space times inverse bind), kTransformFloats
  // a bone, in skeleton order.
  std::span<const float> skinning{};
  // Model-space bone transforms, kTransformFloats a bone.
  std::span<const float> bone_model{};
  std::array<float, kTransformFloats> model_to_world{};
  // The wind's velocity, world axes, m/s.
  std::array<float, 3> wind{};
  // The noise of step 2, 0 to 1: the chains' noise at the scene's clock.
  float noise{};
  bool reset{};
};

[[nodiscard]] ClothState make_cloth_state(const ClothAssetView& asset,
                                          const BodiesAssetView& bodies);

[[nodiscard]] std::uint32_t iterations_for(float dt,
                                           const ClothConstantsRecord& constants) noexcept;

void step(ClothState& state, const ClothAssetView& asset, const BodiesAssetView& bodies,
          const ClothStepInput& input, std::span<float> out) noexcept;

} // namespace bw::cloth

#endif

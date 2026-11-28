# Cloth

How a character's garment moves. A garment is a simulation mesh of
particles, made by the converter from the model's own garment and kept
apart from the rendered mesh. Each tick,
after the character's pose is evaluated, the cloth is stepped: the
particles follow their animated places within limits, fall, take the wind
and collide with the character's bodies. The rendered vertices of the
garment follow the particles through a binding and are blended with their
skinned places in the skinning dispatch.

| Term | Means |
|---|---|
| Particle | a point of the simulation mesh: a bind place and normal, bone weights, a max distance, a backstop distance and radius |
| Animated place | a particle's bind place and normal skinned by its bone weights under the pose |
| Kinematic particle | one whose max distance is under 0.001 m: it takes its animated place each step |
| Dynamic particle | every other particle: it is simulated |
| Piece | a set of particles connected through triangles |
| Tether | a link from a dynamic particle to a kinematic one with a reference length it may not exceed |
| Body | a capsule on one bone of the skeleton, from the bodies asset |
| Reference bone | the bone whose motion the cloth is carried by in part |
| Binding | per rendered vertex: three particles, barycentrics and distances for the position and for the tips of the normal and tangent, and a blend from simulated to skinned |
| Garment | the geometry of a model weighted to the bones a `garment` statement names |
| Simulation sheet | the particles and triangles the step runs on: a piece of the garment that rings the body sampled in columns round it and rows from its top edge to its hem; any other piece its own welded triangles |

## Position

Between [animation](animation.md), which publishes the pose, and the
[geometry feed](geometry.md), which blends the bound vertices in its
skinning dispatch. Fed by [content](content.md), which cooks the cloth and
the bodies. The [scene](scene.md) owns each character's cloth state and
steps it.

```mermaid
flowchart LR
    CT["Content: cloth asset, bodies asset, mesh with cloth id and bindings"] --> SC["Model scene: cloth state per character"]
    AN["Animation: skinning transforms, model-space bone transforms"] --> SC
    GU["Gust and restart from the caller"] --> SC
    SC --> ST["Cloth step: particles in model space"]
    ST --> GF["Geometry feed: particle upload, skinning dispatch blends bound vertices"]
    GF --> PS["Every pass fetches the copy"]
```

## Invariants

1. Cloth is a mechanism. The step is a function of the state, the cloth
   and bodies assets and the step's input: dt, the skinning transforms, the
   model-space bone transforms, the model-to-world transform, the wind, the
   noise and a reset flag. It reads no clock and touches no device.
2. A model has at most one cloth asset and one bodies asset. The mesh
   names its cloth; the cloth names its bodies. Nothing finds either from
   a model's name.
3. A kinematic particle takes its animated place and velocity every step.
   Every piece holds at least one kinematic particle; a cloth asset that
   breaks this does not load.
4. On a character's first step and on a reset the particles take their
   animated places with no velocity, and the step's output is that pose.
   A reset is asked for whenever the character's chains restart.
5. A step's order is fixed: smoothed dt and animated places; the reference
   bone's carry; iterations; kinematic particles and bodies; gravity,
   centrifugal term, wind and damping; body-surface contacts, buckling and
   tethers; then per iteration edge springs, bending elements, area
   springs, max distance, backstop, body collision and the body surface;
   then velocities from positions. The
   constraint tables are built once, in a stated order, so the same inputs
   give the same particles.
6. The step's output is a position and a unit normal per particle in the
   model's space.
7. A rendered vertex with a binding is skinned first; its simulated place
   is read from the particles of this frame; its result is the skinned
   vertex blended toward the simulated one by one minus its blend, so a
   blend of 1 is the skinned vertex. A character with cloth is dispatched
   every frame once its cloth has stepped, with the cloth's latest
   particles.
8. A binding that names a particle the model's cloth does not have fails
   the model's placement by name. A cloth whose bones or bodies name a bone
   the skeleton does not have fails the scene's build by name.
9. Every copy of a model in a scene takes the one cloth state's particles,
   as it takes the one player's pose.

## The step

```mermaid
flowchart TD
    IN["Input: dt, skinning, bone transforms, model to world, wind, noise, reset"] --> S1["Smoothed dt, animated places and normals"]
    S1 --> RS{"First step or reset"}
    RS -- yes --> OUT["Output: positions and unit normals in model space"]
    RS -- no --> S2["Reference bone: carry the part not applied, animated velocities"]
    S2 --> S3["Iterations for dt"]
    S3 --> S4["Bodies at their transforms, kinematic particles to their animated places"]
    S4 --> S5["Dynamic particles: gravity, centrifugal term, wind per triangle, damping"]
    S5 --> S6["Body-surface contacts found, buckling marked, tethers once"]
    S6 --> S7["Per iteration: edges, bending, area, max distance, backstop, collision, body surface"]
    S7 --> S8["Velocities from positions"]
    S8 --> OUT
```

| Datum | Form |
|---|---|
| Constants | gravity, density, minimum particle mass, edge, bending and area stiffness, buckling ratio and stiffness, tether stiffness and scale, damping, collision thickness, friction, drag, lift, air density, linear velocity scale per world axis with its noise slope and offset, angular velocity scale, iterations, maximum iterations, substeps, reference bone, the cloth's own wind |
| State per character | particle positions and velocities in the simulation space, the previous animated places, the previous reference-bone and body transforms, the collider's positions this step and last and its velocities, per particle its body contacts with their ages, the origin, the smoothed dt |
| Simulation space | the world's axes, its origin at the character's world position at the last step |
| Iterations | clamp(round(60 dt iterations), 1, maximum iterations) |
| Wind | one velocity in world axes a step: the scene's gust plus the cloth's own steady wind from its constants |

## Content cloth reads

| Data | Form | Written by |
|---|---|---|
| Cloth | constants, particles each with its collision thickness against the body surface, one layer of consistently wound triangles, up to four tethers per particle, the reference bone, the bodies id | the converter |
| Bodies | per body: bone, centre and unit axis in the bone's space, radius, length between the cap centres; the collider: the body surface near the garment as triangles of skinned vertices, each with up to four bone influences | the converter |
| Mesh cloth id and bindings | the cloth id in the mesh; per group that holds garment vertices, one binding a vertex | the converter |

## Conversion

The solver is given a sheet made for it, not the rendered triangles. The
rendered garment carries pleats, doubled panels and fine cut-outs; on the
solver's bending rule a fold or a sliver moves without bound and tears the
cloth. Every garment is first cut to one welded layer. A closed piece, one
that rings the body, is then sampled at an even spacing into a sheet
without folds, two samples joined only where the garment itself connects
them (a pleat's detour along the garment is short, a slit's long), so
openings and slits stay and pleats do not enter the solver. An open piece,
a panel that does not ring the body, keeps its own welded triangles: columns
laid round the body cannot cover a panel whose extent round it changes with
height. Every rendered vertex, pleats and both layers included, then rides
on that sheet through its binding.

```mermaid
flowchart TD
    GA["Garment triangles"] --> OL["One layer"]
    OL --> WE["Weld"]
    WE --> FX["Fixed vertices and distance from them"]
    FX --> PC{"Piece rings the body"}
    PC -- closed --> SA["Sampled: columns and rows"]
    PC -- open --> KE["Kept: its own welded triangles"]
    SA --> SH["Simulation sheet"]
    KE --> SH
    SH --> WT["Weights"]
    WT --> MD["Max distances"]
    MD --> BS["Backstops"]
    BS --> TE["Tethers and reference bone"]
    TE --> RB["Render binding to the sheet"]
    RB --> BO["Bodies: fitted, under the garment, in reach"]
    BO --> CO["Collider and collision thicknesses"]
```

| Step | From | Gives |
|---|---|---|
| Garment | the `garment` statements of the model's description | the triangles with a vertex on a sway bone, and the body surface, the rest |
| One layer | the garment | of each pair of coincident or offset faces, the one turned away from the body, one orientation per piece |
| Weld | the layer | vertices within 1 mm joined; degenerate triangles and unused vertices dropped: the garment's surface, whose pieces are joined by the weld alone: panels with vertices drawn at one place become one piece, and panels with none stay separate |
| Fixed set and distance | the surface | the vertices whose own weights hold them to the body, and each vertex's distance along the surface from them |
| Simulation sheet | the surface and that distance | per closed piece, columns round the body and rows evenly spaced from the top edge to the hem, joined where the surface connects them, each particle with the surface's weights and distance, fixed near the fixed set; per open piece, the surface's own vertices and triangles, each particle with its vertex's weights and distance, fixed where its vertex is |
| Weights | the sheet and the body surface | fixed particles keep their own; every other is transferred from the body and inpainted |
| Max distance | the sheet's fixed particles and the garment's cone | the kinematic set; distance along the sheet times the cone's chord factor |
| Backstop | the sheet, the body surface and the fitted bodies | clearance to the body along the inward normal, and the nearest body's radius |
| Tethers | the sheet and the kinematic set | per dynamic particle, the closest kinematic particle of up to four islands |
| Reference bone | the sheet's weights | the deepest bone common to every weighted bone's path to the root |
| Binding | every rendered vertex of the garment | one sheet triangle each and a blend from the kinematic set; the vertex keeps the mesh's own bone weights, and its draw keeps its bone map |
| Collider | the body surface, its draws, the sheet's max distances | the body surface welded per draw, of each opposite-wound twin pair one face: the one turned away from its bone, else the one whose own edges agree with its settled neighbours' winding where the other's do not, else neither (a hole only a capsule covers), only the triangles within a moving particle's max distance and one and a half collision thicknesses at the bind pose |
| Collision thickness | the sheet and the collider | per particle, the constants' thickness capped at its clearance from the collider at the bind pose, with a floor |
| Bodies | the body surface, `body_min_size` and the sheet | a capsule per bone large enough to hold one, then the largest capsule inside it that every moving particle clears by the collision thickness at the bind pose, its centre free to move and its ends carried out to the end of the bone's own geometry; kept only when some particle can reach it at the bind pose |

The fitted capsules bound the skin, so a garment lying on the skin would
start inside them: each is made thin enough to sit under the sheet. A body
no particle can reach within its max distance at the bind pose does not
collide; the hands and arms are such bodies. A model with no garment gets
neither a cloth nor a bodies asset. Stiff accessories are not cloth: they
stay on bone chains with colliders, as hair does.

## Components and ownership

| Component | Lives in | Consumed by |
|---|---|---|
| Cloth and bodies payloads and their readers | `src/engine/cloth` | the scene, the converter |
| Cloth state and step | `src/engine/cloth` | the scene |
| Particle upload and the bound vertex's blend in the skinning dispatch | `src/engine/rendering/geometry` | every pass |
| Loading the cloth and bodies, stepping each tick, the gust and the reset | `src/engine/rendering` (the model scene) | hosts and viewers |
| Garment, simulation sheet, weights, maps, tethers, binding and bodies | `tools/content_converter` | the player's first run |

## Boundaries

Above: the scene, which owns the state, passes the pose, the gust and the
reset, and uploads the output. Below: content, which holds the cloth and
the bodies. Beside: animation, which publishes the pose and knows nothing
of cloth; the geometry feed, which takes the particles as given and owns
the blend in its dispatch. Hair and stiff accessories stay on animation's
chains. Which garment
a model has is its description's statement, never engine code.

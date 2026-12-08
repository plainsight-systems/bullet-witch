# Content

How assets reach the game. The game reads one format, ours. A converter
tool writes that format from two inputs: the player's own original install,
converted once on their machine, and the assets we author or upgrade,
published from our side. At run time the loader resolves each asset by id
across layers in a fixed order and hands engine systems runtime objects that
carry no trace of where they came from.

## Position

```mermaid
flowchart LR
    subgraph Player["Player machine"]
        INST["Original install, read-only"] --> CONV1["Content converter"]
        CONV1 --> LOCAL["Converted originals cache"]
        OVR["Local overrides: mods, development"]
        PUB["Published cache"]
        OVR --> LOADER["Content loader"]
        PUB --> LOADER
        LOCAL --> LOADER
        LOADER --> SYS["Engine systems: rendering, materials, animation, physics, world"]
    end
    subgraph Ours["Project side"]
        UP["Upgrade pipelines"] --> CONV2["Content converter"]
        CONV2 --> STORE["Published store and manifests"]
    end
    STORE --> DL["Download client"]
    DL --> PUB
```

## Invariants

1. The runtime reads the cooked content format and nothing else. Readers of
   source formats, the exported characters and the original game's stage
   collision records, exist in the converter tool alone; no runtime module
   links them.
2. Every asset has a logical id derived from the original's path and split
   below container level: a texture inside a model container is its own
   asset. A replacement is a cooked asset with the same id in an earlier
   layer; assets with no original counterpart take `remaster.` ids.
3. Layers resolve per id in one order: local overrides, then the published
   cache, then converted originals. The first layer that holds the id
   answers. Nothing above the loader can tell which layer answered.
4. Original content is never redistributed. Converted originals are produced
   on the player's machine from the player's install into a cache local to
   that machine. The published store carries only assets we authored or
   upgraded.
5. The original install is located once by search, validated by structure,
   recorded by path, and opened read-only. No release version is pinned: any
   install that holds the content the converter needs passes.
6. The game requires a converted-originals cache that records the install it
   was built from. Without one it fails by name and points at the converter.
   That record is the cache's admission: the character and slice imports
   remove it before anything else and write it last, only for a complete
   run, and it names the import's transaction. The game admits a complete
   slice import, named with its set and the hash of every file it read,
   and, as the one explicit exception, the small character import the
   tests use; it refuses by name a record that names no transaction (one
   an earlier converter wrote) or any other.
7. The converter is deterministic: the same input bytes and the same format
   version produce the same output bytes. Every cooked asset carries its
   input hash and format version; conversion reruns per asset when either
   changes, never wholesale.
8. Published assets are verified. A manifest per content version lists each
   asset's id, kind, size and hash. The client fetches the manifest for its
   own content version, downloads what is missing or changed, verifies by
   hash, and admits nothing to the published cache without a manifest row.
9. Play needs no network. The loader runs on whatever the caches hold; the
   download client is a separate step that can be skipped, resumed or
   repeated.
10. A missing asset is a named error carrying the id and the layers searched.
    What a system shows in its place is that system's visible choice, never
    the loader's silent substitute.
11. The cooked format carries a version. A mismatch between a cached asset
    and the loader fails by name; the converter and the download client are
    the only writers of the caches.
12. Every cooked coordinate is in the world's frame (world.md, invariant
    17), and the format's version names that frame, so a cache of another
    frame is refused as another version. Each input is changed into the
    frame once, by the basis of the file it was read from: the exported
    characters by the export's basis, a reflection; the original's own
    numbers (stage collision, authored descriptions, a stored tangent) by
    the original's, a rotation. Triangle indices are kept. Positions,
    normals and tangents change as directions, rotations as rotations,
    scales by axis, and a skeleton's rest transforms and inverse binds by
    the same basis, so they stay each other's inverse.
13. An exported costume's images are cooked uncompressed. Color images
    are linear R16G16B16A16Float, their sRGB codes decoded straight to
    float and rounded once to half; packed images (occlusion, reflectance)
    are the same format, their codes stored as linear values; normal
    images are R8G8B8A8Unorm with all four exported channels (the normal
    sampler rebuilds Z from X and Y, materials.md). Each mip is a 2x2 box of the level above in float, edges
    clamped, quantized only when written. No compression or quality
    setting enters these images' cache key; the block encoders stay for
    inputs that ask for a compressed format.
14. An exported file is read strictly: every key and attribute the
    converter takes is named, and anything else fails the asset by name.
    A morph target keeps the export's per-draw vertex mapping; a curve
    binds by name to a morph target or a material parameter of the model
    it plays on, or fails by name. A clip's length is the source's stored
    end over its rate, never a key count or an editor's play length.
15. A slice import reads a closed manifest of the set's models, clip
    tables and curve clips and refuses an export locator that names a clip
    the manifest lacks or lacks one it names, before writing anything. Its
    transaction, the cache record of invariant 6, is removed first and
    written last, only when every asset converted, and hashes the
    manifest, the locator and every file the import read (models,
    materials, images, rigs, sockets, tables, clip files and curve files),
    so a record never describes a mixed or failed generation.

## First run

```mermaid
sequenceDiagram
    participant Host as game_host
    participant Find as Install search
    participant Conv as Content converter
    participant DL as Download client
    participant Cache as Caches
    Host->>Find: locate the original install
    Find-->>Host: path, structural validation result
    Host->>Conv: import the exported characters and convert the install's stage collision into converted originals cache
    Conv->>Cache: cooked assets, each with input hash and format version
    Host->>DL: fetch manifest for this content version
    DL->>Cache: verified published assets
    Host->>Host: start the loader over overrides, published, converted
```

The converter and the download client are separate steps with separate
progress. Either can run again later: the converter after an install
changes, the client after a new content version is published.

## Loading an asset

```mermaid
flowchart TD
    REQ["request asset by id"] --> O{"in local overrides"}
    O -- yes --> OPEN["open cooked asset"]
    O -- no --> P{"in published cache"}
    P -- yes --> OPEN
    P -- no --> L{"in converted originals"}
    L -- yes --> OPEN
    L -- no --> ERR["named error: id and layers searched"]
    OPEN --> V{"format version and hash check"}
    V -- pass --> OBJ["runtime object handed to the caller"]
    V -- fail --> ERR
```

## Layers

| Layer | Written by | Lives in | Holds |
|---|---|---|---|
| Local overrides | the player, a mod, a developer | a directory the settings name | cooked assets, any id |
| Published cache | the download client | local app data | assets we authored or upgraded, verified against a manifest |
| Converted originals | the converter | local app data | the player's install in cooked form, with the install path and hash summary recorded |

## Asset kinds

| Kind | Cooked form | Consumer |
|---|---|---|
| Mesh | vertex streams in the vertex-pulling layout, with position, normal and tangent alone in stream 0 when the mesh is skinned or shaped; 16-bit index buffer; clusters as index ranges each with a box and, for a draw bound whole to one bone, that bone's index; detail levels as cluster ranges each with a screen size; material ids per range; track bindings, each a track name, a range and a scalar parameter of that range's material template; bone maps per draw; bounds; a rest box per bone when skinned; a frontal-projection UV set when it is an eye; the skeleton id it binds to | rendering, animation |
| Morph set | the shapes of one mesh group: for each target a name and, per vertex of the group, a position delta and a normal delta, each three single-precision floats, so a model whose shapes move hundreds of metres keeps them to the float's precision. The normal delta is the normal computed from the shaped positions less the normal computed from the rest positions, by one function over the same faces | rendering |
| Texture | block-compressed or raw texel data with mip chain, format, color space | rendering |
| Material | template name, blend mode, static switch values, parameter values, texture ids, profile ids; a screen effect is a material of a screen-effect template | materials, post-processing |
| Effect | emitters, each with a material id, an element kind (sprite, ribbon, mesh), curves over life, of which one may write a particle value, and a sub-image sheet with its cutouts; the effect's authored bounds, or a flag that a CPU simulation computes them | effects, rendering |
| Shader artifact | the shader system's artifact, built by `shader_compiler` | shader system |
| Skeleton | bones in parent-first order with names; per bone a local rest transform and an inverse bind matrix, three rows of four floats; the rig id the model is played with; the secondary rig id, empty where the cache holds none | animation |
| Secondary | a costume's rig of rigid bodies driven by its skeleton: roots on control points, jointed bodies with a mass capsule (mass, centre of mass, inertia), a contact sphere and normalised responses, each dynamic body's applied acceleration in its own frame, character colliders with their shrunk and source radii, attachments, the full table of pairs that do not collide, the wind record, the simulation space and its motion scales (velocity and acceleration scales per axis, their clamp, the external force); the hash of the skeleton's bone names it binds to | physics, animation |
| Animation clip | for one skeleton, per bone track and channel a constant or keys with times and values as stored; named weight tracks, each a constant or keys of one float; rate, interpolation, key encoding; event tables; whether it loops, where that is known; a blend-in and a blend-out time where stored | animation |
| Clip set | samples of clip id, coordinate and rate scale on one or two axes, smoothing parameters, and the segments or triangles computed from them | animation |
| Rig configuration | per skeleton: the layer stack and its masks; groups of layers; roots, each a control point; aim bindings | animation |
| Grade | per stage: exposure compensation, the exposure range, white balance, colour correction, the curve's slope, toe, shoulder, black clip and white clip, bloom intensity, vignette, grain; beside it the original stage's tone, luminance and correction values recorded by name | post-processing |
| Profile set | the skin profiles of the game: per profile a near and a far radius per channel with a weight, a transmission tint and extinction, and the second specular lobe's roughness ratio and mix | rendering |
| Probe set | the probe grids of one stage: for each grid an oriented box, its lattice size, and nine spherical harmonic coefficients per color channel for each probe | lighting |
| Collision | one object's or stage piece's description: simple collision, which is simple shapes (spheres, boxes, capsules, convex hulls, the hulls of a mesh that is not convex made by the converter), each with its switches for queries and simulation, grouped by part with a mass, damping, a start state and a physical material per part, or for a stage piece a coarser triangle mesh; a complex triangle mesh with a physical material index per face; the flag saying which answers simple and complex queries; and the constraints between parts | physics |
| Stage | one stage variant, `stage.<namespace>.<variant>`: the meshes it draws by id; each placed instance, a mesh and a transform in the engine's frame; its sky (none, its own or a shared one) with the sky's authored rotation and height; its reflection captures (a default, then spheres or oriented boxes in priority order), each a cube id or one colour and the environment set it gives, with the region and row of the source it came from; its environment sets, each naming the source block it came from, each one directional light (direction and illuminance), a uniform sky luminance, exponential height fog, the camera's far distance, the luminance of one content unit of light, which carries the whole-scene filter in front of the exposure meter, and the exposure (compensation, range, gamma, bloom intensity), or none for a stage that authors none; its collision piece ids; the gimmick meshes it keeps resident; its resident collision pieces, one per hit definition a gimmick model or a fixed model of the stage publishes; its gimmicks, each a slot, its part meshes on the joints of its skeleton, its resident collision pieces and its motion clips; per mesh its visibility volumes (a sphere each, in the mesh's space) and per draw its volume and class; its three visibility class distances, or none when the stage authors none; the material clips it plays; its stage number; its spawn and facing, or that no script places the player; and its authored inspection view, or that it authors none | the game's stage policy, scene renderer |
| Physical materials | the game's table: per material friction, restitution, density, the combine modes and a surface type | physics |
| Skeleton bodies | per skeleton: a body by bone name, each with shapes, a mass, a physical material and whether it follows its owner, stays kinematic or simulates, and the constraints between them with their axes and limits | physics |
| Breaking object | one object's tree of clusters and pieces: per piece its shapes, mass, physical material and threshold; the connections between siblings; anchored pieces; what is removed on breaking; the mesh drawn while whole and the mesh of the pieces | physics |
| Script, audio, text, level data | defined by their slices in the same cooked-asset frame | their systems |

Every kind shares the asset header: id, kind, format version, input hash,
payload size. Readers of the payload are per kind and live with the
consuming system's loader.

## Identity

| Original | Asset ids |
|---|---|
| an exported model, `out/PW0/export/SK_PW0.glb` or `out/m20/export/SK_m20.glb`, with its material records | `model.pw0.mesh`, `model.pw0.mesh.material.<n>` (n the draw's place among the visible draws in source draw order), `model.pw0.mesh.skeleton` |
| an exported model's morph targets, one set per draw with a target that moves | `model.pw0.mesh.shapes.<n>`, n the draw's place among those draws |
| an image an exported costume's material records name | `model.pw0.texture.dds.<image name, lower-cased>` |
| a texture shared between models | `shared_texture.<group>.dds.<name>` |
| a record with no name of its own | the container path from the data root, lower-cased, dots for slashes, plus the record's short name |
| an effect, numbered inside a pack with no name | `effect.<pack>.<number>`, its emitters' materials `effect.<pack>.<number>.material.<n>`, a sub-image sheet merged from the pack's numbered textures `effect.<pack>.sheet.<first number>` |
| a stage's grade, which carries the original stage's recorded values | `stage.<name>.grade` |
| the collision records of one `hit/cpe_hit.cpr`, read together | the container path's id with `collision` as its record name |
| the physical materials and a character kind's bodies, which we write from the values the original holds | `remaster.physics.materials`, `remaster.chara.<kind>.bodies` |
| an object and its twin, read together as one breaking object | the object's container id with `breaking` as its record name |
| a clip of the exported clip table `out/clips/PW0/export/clips.json` | `model.pw0.motion.compress.<clip>`, the name the table gives it |
| a clip the export's clip locator names (a skeletal clip or a face, shape or material curve clip) | the id the locator gives it, `model.<model>.motion\|shape\|matanim.<compress\|nocompress>.<clip>`; one curve file may serve two models' ids |
| a character's clip sets, which we write from the values the original holds | `remaster.chara.pw0.set.<name>` |
| a character's rig configuration: its authored description with its lead model's exported rig file and sockets (layers, upper mask, aims; control points go to each model's skeleton) | `remaster.chara.pw0.rig` |
| an asset we author with no original | `remaster.<path>` |

Ids are the names the original content already carries for its records,
lower-cased: dotted, unique across the install, and indexed by its own
catalog files. Assets the converter splits out of one record take that
record's id plus a suffix. The converter assigns them; the manifest and the
overrides use the same ones.

## Material mapping

What the converter maps from the original game's material data onto the
[material system](materials.md). The original data decides the values; the
mapping is ours, and the material system knows none of it.

| Original material data | Maps to |
|---|---|
| Base texture, second base texture with its blend, third base texture with a mask | diffuse albedo inputs and a layer switch |
| Normal texture | normal input, a static switch |
| Texture in the ambient-occlusion slot | the lit template's packed occlusion and reflectance texture and its static switch |
| Specular exponent and coefficient, reflectivity, Fresnel constants | roughness and the reflectance curve of the lit template |
| Reflection tint and base-brightness weights | the lit template's specular tint and its base-luminance weight on reflectance |
| Alpha Fresnel constants | the lit template's opacity curve |
| Environment reflection controls, subsurface marker and its level | recorded by name with their values; no parameter is derived from them |
| Environment and illuminance texture slots | recorded by name with the texture id |
| Constant color, illuminance, ambient | diffuse albedo tint, emissive, and an ambient term that belongs to the renderer |
| Blend marker and the base texture's alpha | blend mode: a marked material is translucent or additive by the marker's tag; an unmarked one whose base alpha is binary is masked; every other is opaque |
| Light list, spherical harmonics, lightmaps, shadow and fog constants | nothing in the material; lighting data for the scene renderer |
| Effect elements and screen filters | materials of the blended templates and of the screen-effect templates, with the filter textures as their texture ids |
| Texture motion on a model an effect's emitter draws | a curve over life of that emitter, for the offset as a particle value |
| Texture motion at one rate over its whole length, on any other mesh with no skeleton | the material's rate for that texture-coordinate set, and no clip |
| Any other texture motion on such a mesh | a row of a curve table, which is a raw float texture the converter writes, and the material's table, row and period for that texture-coordinate set |
| Texture motion on a character's mesh | weight tracks in a clip of the character's skeleton, and the mesh's bindings of those tracks to the offset parameters of the ranges they move |
| A stage material shared by many meshes | one material per mesh and material index, each mapped from the shared record, so a stage mesh names its materials as every mesh does |
| A stage material with no blend state | opaque, or masked at its alpha-test reference (a share of 255) when its draw list tests alpha; one with a blend state is translucent; a sky material's test is not established and it is drawn without one |
| A stage material's selector | its vertex colour and vertex illumination features, whatever its blend or alpha test: with the first, the draw's stored colour, all four channels, multiplies the surface; with the second, the draw's stored light colour is its precomputed diffuse light, added to the diffuse indirect light |
| A stage draw's stored colours | the first colour exactly as stored; the light colour, in shared-exponent form, wherever the export carries it, beside the first colour or in its place |
| A character draw | opaque, masked at its alpha-test reference or translucent, as its record states per draw |
| A stage's lighting, fog and exposure | converted per region into environment sets: the original's keyed per-region values, taken at the time each region's row names, become the light, sky, fog, far distance and exposure fields; a value with no counterpart is recorded, not converted |
| A stage's regions | each becomes a reflection capture in authored order, its box or sphere in the engine's frame, its cube or colour resolved from the stage's table by its region id |
| Several texture-motion channels of one name on one stage mesh | each channel feeds the slot the export's destination table maps it to; a slot's curve is the sum of the channels mapped to it, sampled at every key of each; a slot no channel maps to holds zero |
| A gimmick's hit definition | a collision piece of its own: a character-hit record as simple meshes, an environment-hit record as complex meshes; a physics-body record is not a collision piece and is not cooked |
| A stage material with no highlight | no reflectance at either end of its curve |
| A stage colour texture | the game's texel values as stored, which are linear |
| A stage triangle | wound so its front faces the way its normals do, as a character's |
| A stage material's shader variant | the one the engine draws must be in the game's embedded registry under the material's own key, or the cook fails |
| A stage normal texture on a mesh that stores no tangent frame | recorded by name, not mapped: the surface is drawn without it |
| A texture named in two roles (colour, normal, packed) | one texture per role, the second at the id with the role's suffix |

The 14 feature axes of the original collapse onto a handful of switches
because several axes only add lighting inputs. The converter records every
original field it leaves unmapped, by name, in a file of its own beside the
converted material; the cooked material carries none of them and the game
never opens that file. The mapping carries a revision that enters each
material's input hash, so a change to it reconverts materials and nothing
else.

## Substitution

A replacement is a cooked asset with the same id in an earlier layer. It may
reference assets that have no original counterpart under `remaster.` ids,
which exist only in the layer that ships them. Nothing is edited in place
and nothing is re-converted.

| Case | Authored source | Cooked asset the converter writes | What else changes |
|---|---|---|---|
| One texture, a 4K repaint of `graphics/chara/PW0/texture/pw0_body_d` | PNG or EXR | a texture with that same id | nothing: the mesh and material keep referencing the id |
| One material, a new look on the same mesh | material text: template, switches, parameters, texture ids | a material with the same id | may reference new `remaster.` textures published with it |
| A character model, re-authored on the original rig | glTF with the original skeleton's bone names | a mesh with the original mesh id, its skeleton id unchanged, its new textures and materials under `remaster.chara.pw0...` | the original animations still bind |
| A character model with its own rig | glTF with skeleton and animations | mesh, skeleton and animations under new ids, the mesh id the original one | the game's reference to the character resolves to the new rig as a set |

A pipeline that upgrades many assets states a rule instead of writing each
replacement: "every material whose base texture has normal, roughness and
reflectance maps published becomes the lit template bound to those maps".
The
converter knows every reference from the original material blocks and emits
the replacement materials, each under its original id, in the same content
version as the maps they reference.

The cooked mesh names the skeleton id it binds to; a mesh whose skeleton id
is absent from every layer fails to load by name. The converter accepts
authored sources, glTF, PNG and EXR, material text, clip set and rig
configuration text with its garment statements, beside the original
formats, and writes the same cooked assets from either.

A developer or a modder points the converter at a source directory and it
writes the cooked assets into the local overrides directory, which the
loader searches first. Iterating on a texture is: save, convert that
directory, relaunch.

## Publishing

```mermaid
flowchart LR
    SRC["Upgrade pipeline output or authored source"] --> CONV["Content converter"]
    CONV --> ASSET["Cooked assets"]
    ASSET --> MAN["Manifest: id, kind, size, hash, content version"]
    ASSET --> STORE["Published store"]
    MAN --> STORE
```

A content version is published whole: a manifest and the assets it lists.
The game build names the content version it reads. Older versions stay in
the store until no supported build names them.

## Components and ownership

| Component | Lives in | Consumed by |
|---|---|---|
| Cooked format: asset header, per-kind payload layouts, format version | `src/engine/content/public/bw/content` | loader, converter, every consuming system |
| Asset id scheme | `src/engine/content/public/bw/content` | loader, converter, manifest |
| Loader: layers, resolution, header and hash checks, handles | `src/engine/content` | engine systems |
| Install search and structural validation | `src/engine/content` | `game_host`, converter |
| Download client and manifest | `src/engine/content` | `game_host` |
| Content converter: the exported characters' importer, the exported stages' importer, the stage collision reader, per-kind writers, manifest writer | `tools/content_converter` | the player's first run, the project side |
| Stage package payload and its decoder | `src/engine/content/public/bw/content` | the game's stage policy, the converter |
| Upgrade pipelines | outside this repository | the converter, as input |

## Boundaries

Above: every engine system that owns an asset kind reads its payload through
a handle the loader gives it, and never a path. Below: the file system and
the network, behind the caches and the download client. Beside: the
converter, the only code that reads source formats, which shares the
format and id code with the runtime and nothing else. The original install
is never written, never copied whole, and never leaves the player's machine.

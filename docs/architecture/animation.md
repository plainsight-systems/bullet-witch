# Animation

How a character's pose is made each tick. Animation plays the clips it is
asked to play, blends them in layers, turns the bones its aims move,
takes each character's root motion as time advances, and publishes one
pose per character, its weight tracks and its timed events. It holds
no rule about which clip follows which: that is an animation
controller's for continuous motion, one per kind of character, and an
ability's for the clip it holds; the character controller beside them
names nothing in animation terms.

| Term | Means |
|---|---|
| Clip | per bone of one skeleton and per channel, a constant or keys; weight tracks; a rate, an interpolation and timed events; whether it loops where that is known, and a blend-in and a blend-out time where it has them |
| Weight track | a named track of one float over time in a clip, a constant or keys |
| Pose | one local transform per bone, in skeleton order |
| Layer | one slot of a character's fixed stack: the base, an additive layer or an override layer; a layer above the base has a weight |
| Source | what a layer plays: one clip, or a weighted set of clips |
| Weighted set | clips placed on one or two axes and blended by where a coordinate falls among them |
| Control | a step after the layers that moves bones in model space: an aim |
| Root | a control point of the skeleton: three points carried by up to three bones, giving a frame under the pose |
| Request | play this source on this layer from this start, looping or not, over this blend time on this curve, at this rate, and above the base with a blend-out time and whether it holds at its end; or set the rate of this layer's source; or stop this layer over this blend time on this curve; an accepted play has an id, which its play events name |
| Start | where a requested source begins: a time, a phase of its length, or the phase the layer's current source is at |
| Mask | a weight per bone of one skeleton |
| Group | a named set of a rig's layers, declared in the rig configuration, on which abilities' clips play, one at a time; a layer is in at most one group, the base layer in none, and a group may be empty |
| Fact | what an animation controller reads each update: its character's velocity, facing, movement mode, crouched and aim point, and the tags of the character's owner |
| Pose option | per character, whether its pose is built always or only when it was drawn recently |
| Drawn recently | the [scene](scene.md) reported the character's instance as drawn into a view within the last second of the world's time |

## Position

Between the character code of the game, which decides what a character
does, and the [geometry feed](geometry.md), which turns a published pose
into vertices. Fed by [content](content.md), which holds skeletons, clips
and the rig configuration. Beside the world, which owns each
character's transform and passes on the [scene](scene.md)'s report of which
characters were drawn.

```mermaid
flowchart LR
    CC["Character controller: intent, movement, gameplay state"] -. "facts, read" .-> AC["Animation controller, one per character kind: reads facts and tags, requests continuous motion"]
    OW["Owner of abilities: tags"] -. "tags, read" .-> AC
    AC --> AN["Animation: layers, sources, fades, controls, phases of an update"]
    AB["Ability: the clip it holds"] -- "play this clip on this layer" --> AN
    CT["Content: skeleton, clips, clip sets, rig configuration"] --> AN
    W["World: character transform, the tick's step, which characters were drawn recently as the scene reports it"] --> AN
    AN --> GF["Geometry feed: skinning transforms with a note when changed, weight tracks by name"]
    AN --> MS["Material system: weight tracks by name"]
    AN --> MV["Movement: root motion"]
    AN --> EV["Game and audio: typed events"]
    AN -- "play events, finished, time left" --> AC
    AN -- "play events, finished, time left" --> AB
```

## Invariants

1. Animation is a mechanism. It plays what requests name and holds no rule
   about which source follows which or when. The same requests, facts,
   drawn notes and steps in the same order give the same poses; time enters
   through the tick's step alone.
2. A character's requests come from two kinds of caller and from nothing
   else. Its animation controller requests the sources of continuous
   motion, such as locomotion, falling and crouching, and its aims. An
   ability requests the clip it holds on a layer it names; the layer's
   group follows from the layer.
   A character controller owns intent, movement and gameplay state,
   names no clip, set, layer or blend time and calls nothing in
   animation. The animation controller reads the facts each update;
   nothing hands them to it. Input, AI and a cutscene timeline are intent
   providers: each reaches a character through its character controller.
3. Nothing outside an animation controller and an ability reads a
   clip's name, length or time, and an ability reads them only for the
   clip it holds. Abilities' clips play one per group, on the layers the
   groups name; a layer no group names is not a layer abilities' clips
   play on. A play on a layer in a group stops the group's other layers
   over the new play's blend time as requested, on its curve; a layer
   already stopping keeps the shorter of the time its stop has left and
   the new one. A play on a layer in a group whose mask gives the root
   bone weight also stops, the same way, every other layer in a group
   whose mask gives the root bone weight, whatever its group. Every
   accepted play has an id and raises, once each, blended in, blending out
   and ended; blending out and ended say whether it was interrupted. A
   play stopped by a newer play on its layer or in its group, or by a stop
   request, is interrupted; a play that ran out and blended out on its own
   is not; a play blending out on its own and then stopped raises no
   second blending out and ends interrupted. Whoever made a play reads its
   events: the animation controller or the ability. An ability whose clip
   was interrupted ends itself. Movement receives root motion. Gameplay
   receives typed events.
4. A clip holds, per bone track and per channel of rotation, translation
   and scale, a constant or keys. A key is a time in frames at the clip's
   rate and a value. The clip states its rate, its interpolation, one of
   step, linear and cubic, and its key encoding. Conversion keeps stored
   key times and values exactly and resamples nothing. A clip also states
   whether it loops where that is known and, where it has them, a blend-in and a
   blend-out time. These are data an animation controller reads when it
   makes a request; animation applies none of them by itself.
5. Sampling is a pure function of a clip and a time. No state is kept
   between samples. A rotation is interpolated on the shorter arc and
   normalized.
6. Looping belongs to the request. A looping source's time wraps. A source
   that does not loop reports that it finished when it reaches its end
   while its layer still holds it; one whose layer has faded to nothing
   first never reports it, and its play's ended event is the report that
   it is over.
   On the base layer it then holds its last key. On a layer above the
   base it is stopped when its time left reaches its request's blend-out
   time, and the stop takes that time; under a request that says to hold
   it stays on its last key and is not stopped. A layer reports whether
   its current source finished, the time it has left and the play that
   put it there. A request names its source's start: a
   time, a phase of the source's length, or the phase of the layer's
   current source, which keeps two sources of different lengths in step
   across a fade. A request may set the rate of a layer's current source,
   and the source plays on from where it is.
7. A pose is local transforms in skeleton order, parents before children.
   A bone a clip has no track for takes the skeleton's local rest
   transform. Poses blend as a weighted sum with every rotation taken in
   the hemisphere of the first, then one normalize.
8. A character has a fixed, ordered stack of layers: a base layer over
   every bone, and above it additive and override layers. The stack is
   evaluated from the base up. The base layer's weight is one. A layer
   above the base has a weight, zero while it holds no source. A request
   to play on it moves the weight from where it is to one over the
   request's blend time on the request's curve; a stop moves it to zero
   the same way, and at zero the layer holds no source. A source
   requested on a layer that holds none is taken whole, and the layer's
   weight alone fades it in.
9. A layer cross-fades to a requested source over the request's blend time
   on the request's curve, smoothstep unless the request names linear. A
   request that arrives during a fade starts a new fade from the layer's
   blended output so far; the earlier fade runs on beneath it and ends when
   the newer one ends. A request for a source that still has weight in the
   layer has its time shortened by that weight.
10. A weighted set is one source. Its weights come from where the
    request's coordinate falls among its samples; at most three samples
    result from a lookup; a weight at or under 0.00001 is dropped, samples
    naming one clip are merged, and the rest are normalized to sum to one.
    The set holds one normalized time, and each clip is sampled at that
    time times its own length.
11. An additive layer applies a delta to the pose beneath it at the
    layer's weight: translation added, rotation multiplied. Additive clips
    are stored as deltas. A bone an additive clip has no track for has no
    delta.
12. An override layer replaces the pose beneath it on the bones of its
    mask, at the layer's weight times each bone's mask weight, blended in
    local space. A mask is a weight per bone. A bone at full weight takes the layer's transform; a bone
    at or under the threshold keeps the pose beneath.
13. Root motion leaves the pose. The root bone's track is read at the
    previous and the current time, split at a loop, and the difference is
    taken in the character's model space, the mesh's own axes (the
    world's frame at the identity: +x forward, +z up), which movement
    turns to the world when it uses it; the pose's root is held
    at the clip's first frame. Within a layer the differences of its
    sources are blended by their weights. Root motion is the base layer's,
    unless an override layer's mask gives the root bone weight, and then
    it is the topmost such layer's that holds a source and is not
    stopping, whatever began the stop; a layer blending out on its own
    still gives the tick in which that begins. A clip's root
    translation is a vector in the mesh's own axes; the converter writes
    the root track of a clip that travels in a direction so that it
    travels the way the character moves.
14. A clip's events are typed and timed in the clip's frames. The events
    between the previous and the current time, split at a loop, are
    collected as time advances and handed out after the pose is final. A
    weighted set reports the events of its heaviest clip.
15. A clip's weight tracks are sampled at the clip's time with its pose.
    A clip may hold weight tracks and no bone track; it is then an
    additive clip that moves no bone. Weight tracks blend where poses
    blend and by the same weights: in a fade and in a weighted set, each
    source's value times its weight, summed, a track a source lacks
    counting as zero there. An additive layer adds its tracks, times the
    layer's weight, to those beneath. An override layer gives those
    beneath times one minus the layer's weight, plus its own times the
    layer's weight, whatever its mask and whether or not its source
    carries the track, so at full weight a track beneath that the layer
    lacks is zero. The result is published by name,
    each track at its value and nothing else; a track no live source
    carries is not published. What a name drives is its consumer's to
    bind. A face clip is such a clip, whose tracks name shape targets: a
    character's rig has one additive face layer per face pool, `face1`
    and `face2`, and the game's face bank b plays on pool b - 1. A clip's
    FAC events drive them: an event first retires its layer's expression,
    which plays on at its own rate and fades out on its own over the
    event's duration, added beside what follows; then an event of nonzero
    weight plays the clip of its face slot on that layer at full weight at
    once, its curve slowed to last the event's duration. A slot with no
    clip, or whose clip the model lacks, plays nothing. A source leaving
    on its own this way is added at its own weight whatever its layer's,
    and only an additive layer holds one. A model
    that is not a character, such as M20, has its own skeleton and rig and
    plays its motion, shape and material clips on three layers, started
    together.
16. Controls run after the layers, in model space, before anything is
    published. Each has a weight, and its result is blended with the pose
    it was given, in local space, by that weight. An aim's weight moves
    toward one while it is given a point and toward zero while it is
    not, linearly over its binding's blend time. An aim finds one
    rotation, the shortest that carries its end bone's aim axis onto the
    direction to the point, and turns each bone its binding lists by that
    bone's share of it. A character's controller gives the aim its point
    while its raised state lasts; Alicia's lasts a fixed time after each
    accepted shoot input, held while her upper layer plays, and selects
    her raised posture on her base and upper layers as it starts and ends.
17. A root's frame is a function of the pose alone: its three points
    carried by its bones' skinning transforms, the first point its place,
    and taken into the world by the character's transform. At the bind
    pose it is the bind frame of the bone at that control point. A root
    holds no state.
18. Advance runs for every character every tick. Each character carries a
    pose option its animation controller sets: always, which it has unless
    set otherwise, or when drawn. An always character is evaluated every
    tick. A when-drawn character is evaluated on its first tick and on
    every tick it is drawn recently. Whether an instance was drawn is the
    [scene](scene.md)'s to say, for the main view and the shadow views
    alike; the report describes a frame some frames back, and the world
    holds it for one second of its time and passes it on as a note per
    character. With no renderer no character is drawn recently. A
    character that is not evaluated loses no time, no event and no root
    motion; its pose, its bone transforms and its weight tracks stay those
    of its last evaluation, and its pose is not stated as changed.
19. Evaluation of one character reads its advanced state and immutable
    skeleton and clip data, and writes its own pose and control state.
    Characters are evaluated as tasks that share nothing else.
20. Root motion is taken in Advance and read by movement when Advance
    ends, before the pose is evaluated, in the same tick. Everything else
    is published at one fence per tick: skinning transforms with a note
    when they changed, weight tracks by name, model-space bone transforms,
    and then the events.
21. A request that names a source of another skeleton, a layer the
    character does not have, a set with no samples, a clip with no bone
    track on a layer that is not additive, a stop of the base layer, a
    rate set on a layer that holds no source, a start past its source's
    end, an aim binding whose shares do not sum to one, a root naming a
    control point the skeleton lacks, a mask or binding naming a bone the
    skeleton lacks, a base layer in a
    group, a group naming a layer the rig does not have, or two groups of
    one name fails by name. Nothing plays the rest
    pose in its place.
22. Animation depends on content, core and the platform's tasks, and on
    nothing in rendering; the drawn note reaches it as an input, from the
    world. A run with no renderer runs all three phases, with no character
    drawn recently.
23. A rigid object with a skeleton of its own uses the same clips, layers
    and phases as a character. Its requests and its pose option come from
    the world code that owns the object, and from nothing else.

## An update

```mermaid
flowchart TD
    RQ["Requests, the character's world transform, its drawn note, the tick's step"] --> AD["Advance, every character: apply requests, move time, advance fades, collect events, raise play events, take the root difference"]
    AD --> NP{"Pose option is always, or this is the first tick, or the character was drawn recently"}
    NP -- no --> PB
    NP -- yes --> SM["Sample each live source of each layer: its pose and its weight tracks"]
    SM --> BL["Blend poses and weight tracks: fades within a layer, then the stack from the base up"]
    BL --> CN["Controls: aims, in model space"]
    CN --> LM["Local to model: parents before children"]
    LM --> PB["Publish at the fence: skinning transforms, weight tracks, bone transforms, then events"]
```

| Phase | Reads | Writes | Runs for |
|---|---|---|---|
| Advance | requests, the step, each source's clip lengths and rates, the root track, the event tables | each layer's sources, times and fade weights; each layer's weight; the collected events; the root difference, which movement reads when Advance ends; finished and time-left notes naming each layer's play; play ids and play events | every character |
| Evaluate | the advanced state, clip tracks, the skeleton's local rest transforms, masks, control bindings, the character's world transform | the pose in local and in model space; the blended weight tracks; an aim's interpolated point | always characters every tick; when-drawn characters on their first tick and when drawn recently; as tasks |
| Publish | the model-space pose, the skeleton's inverse bind, the blended weight tracks | skinning transforms as model space times inverse bind, three rows of four floats per bone in skeleton order; weight tracks by name; model-space bone transforms; events | every character, at one fence; a character not evaluated publishes its events, its weight tracks as last evaluated, and no pose as changed |

## Layers, sources and fades

```mermaid
flowchart LR
    S1["One clip at its time"] --> F["Layer: live sources and their fade weights"]
    S2["A weighted set at its normalized time"] --> F
    F --> BASE["Base layer: every bone"]
    F --> ADD["Additive layer: delta at the layer's weight"]
    F --> OVR["Override layer: mask times the layer's weight"]
    BASE --> ST["Stack, base up"]
    ADD --> ST
    OVR --> ST
    ST --> P["Pose in local transforms"]
```

| Layer kind | Plays | Applied as |
|---|---|---|
| Base | a clip or a weighted set, over every bone | the pose and the weight tracks the stack starts from |
| Additive | a clip stored as a delta | translation added and rotation multiplied onto the pose beneath, at the layer's weight; its weight tracks added at the layer's weight |
| Override | a clip or a weighted set | a local-space blend toward the layer's pose on the masked bones, by layer weight times mask weight; its weight tracks blended with those beneath by the layer's weight |

A layer holds as many sources as it has unfinished fades, and a layer
above the base holds none at weight zero. A mask is a weight per bone. A
description may give it as branches, each a root bone and a depth along
which the weight rises to full, or as the bones themselves.

## Weighted sets

| Part | Form |
|---|---|
| Sample | a clip, a coordinate and a rate scale |
| Axis | one or two; each a range, clamped or wrapped, and a smoothing time |
| Lookup on one axis | the segment holding the coordinate gives two weights, `1 - f` and `f`; past a clamped end, the end sample alone |
| Lookup on two axes | the triangle holding the coordinate gives its barycentric weights; outside the triangles, those of the nearest point on the perimeter |
| Time | one normalized time for the set; the set's length is the inverse of the weighted sum of each clip's rate over its length, and time advances against that length |
| Smoothing time, per axis | the coordinate is filtered through a spring-damper before the lookup; zero is off |
| Weight speed, per set | limits how fast a sample's weight moves, so a sample leaving the lookup fades out and more than three can be live; zero is off |
| Time left | from the set's blended length |

Segments and triangles are computed when a set's description is converted.
With both smoothing parameters at zero a change of coordinate takes effect
in the same update.

## Controls

| Control | Request | What it does | State |
|---|---|---|---|
| Aim | a point, in world or model space, or none | finds the single rotation that carries its end bone's aim axis onto the direction to the point, held within a clamp angle, and turns each bone of its binding by that bone's share of it; the point may be interpolated over a time | the interpolated point and the weight |

A point given in world space is brought into model space by the
character's world transform, which is an input of every update.

The bones of hair, garments and accessories that no clip drives keep
their animated pose: no control moves them.

## The controller boundary

```mermaid
flowchart LR
    IN["Input, AI or a cutscene timeline: intent"] --> CC["Character controller"]
    CC -. "facts, read: velocity, facing, movement mode, crouched, aim point" .-> AC["Animation controller"]
    OW["Owner of abilities"] -. "tags, read" .-> AC
    AC -- "requests: source, layer, start, looping, blend time, curve, rate, blend-out time, hold, stop, coordinates, aim point" --> AN["Animation"]
    AB["Ability"] -- "requests: the clip it holds, its layer, start, blend time, curve, rate, blend-out time, hold, stop" --> AN
    AN -- "play events, finished, time left" --> AC
    AN -- "play events, finished, time left" --> AB
    AN -- "root motion" --> CC
    AN -- "typed events" --> GP["Gameplay and audio"]
```

| Crosses the boundary | From | To | Never carries |
|---|---|---|---|
| Facts, read each update | character controller, owner of abilities | animation controller | a clip, set, layer or blend time |
| Requests for continuous motion and aims | animation controller | animation | gameplay state |
| Requests for the clip an ability holds | ability | animation | gameplay state |
| Finished, time left and the play, per layer | animation | whoever made the play | |
| Play events: blended in, blending out and ended, the last two saying whether the play was interrupted | animation | whoever made the play: the animation controller or the ability | |
| Root motion | animation | movement | |
| Typed events | animation | gameplay and audio | a clip's name or time |

A moment in a clip that gameplay acts on, such as a hit frame or the point
from which an action may be cancelled, is a typed event on the clip.

## Content animation reads

| Data | Form | Written by |
|---|---|---|
| Skeleton | bones in parent-first order with names; per bone a local rest transform and an inverse bind matrix, kept as written and inverted once at load for the bind pose | the converter |
| Clip | per bone track and channel a constant or keys; named weight tracks, each a constant or keys of one float in the clip's frames; rate, interpolation, key encoding; event tables of kind, frame and payload; whether it loops, where that is known; a blend-in and a blend-out time where stored | the converter |
| Clip set | samples of clip id, coordinate and rate scale; axes; smoothing parameters; the computed segments or triangles | the converter, from a description we write from the values the original holds |
| Rig configuration | per skeleton: the layer stack, with a mask for each override layer and a face layer for each face pool; groups, each a name and the layers it holds, a layer in at most one and the base layer in none; roots, each a control point of the skeleton; aim bindings with end bone, aim axis, bones and shares, blend time and clamp; face slots, slot k the clip of face expression k and the face layer its expression's bank plays on, or none; the aim pitch limits of the character's controller, four by target side and stance, with the bound above which none applies | the converter, from a description we write and the lead model's exported rig and sockets: the layers and aims from the description, checked against the export; the upper mask, the face slots and the pitch limits from the export; each model's control points go to its skeleton |

## What is published

| Output | Form | Read by |
|---|---|---|
| Skinning transforms | three rows of four floats per bone, model space times inverse bind, in skeleton order, with a note when changed | the geometry feed |
| Weight tracks | one float per named track of a live source, as blended | whichever system binds the name: the geometry feed binds shape targets, the material system binds parameters |
| Model-space bone transforms | one transform per bone | the world, for what is placed on a bone |
| Events | kind, payload and the character, in time order | gameplay and audio |
| Finished, time left and the play, per layer; play events, per play | a note, a time and a play id; the play, the event's kind and whether the play was interrupted | whoever made the play: the animation controller or the ability |

Root motion is not published at the fence. Advance takes it, one
transform per character per tick in the character's model space, the
mesh's own axes, and movement reads it when Advance ends, before the pose
is evaluated.

## Secondary motion

```mermaid
flowchart LR
    P["Player: layers, face, aims"] --> M["Model and skinning transforms"]
    M --> BR["Bridge: places, rest frames, pushes"]
    BR --> SC["Physics scene: one step"]
    SC --> BR2["Bridge: output bones"]
    BR2 --> PAL["Player: one palette"]
```

- The bridge belongs to one character instance and holds its simulation
  space with the character's last translation and velocity, its wind
  adaption count and its time; the physics scene holds the bodies, and its
  wind sources the wind.
- Each drive states the space's last and present places, by which the
  scene carries the rig, and a dynamic body's pushes: the space push from
  the character's velocity and acceleration scaled per axis of the space
  (a sustained drive: constant speed still pushes, a zero move does not),
  the asset's external force, and the wind, the scene's wind at the body's
  position as a force over its mass; its joint's motor holds its rest
  frame. A body's applied acceleration from the asset is the scene's, not
  the bridge's.
- A root follows its control point's frame: the three points skinned by
  their influences, origin the first, x toward the second.
- A dynamic body's rest frame is its parent's place times its bind
  relation, whatever the clip does with its bone; an output bone takes
  its evaluated transform moved by its body's motion away from that rest
  frame, so a rig at rest leaves the pose as evaluated.
- The written bones' descendants follow from their evaluated local pose;
  every other bone keeps its evaluated transform.

## Components and ownership

| Component | Lives in | Consumed by |
|---|---|---|
| Skeleton payload and its reader | `src/engine/animation` | meshes that bind to it, clips, the converter |
| Clip, clip set and rig configuration payloads and readers | `src/engine/animation` | the player, the converter |
| Sampling and pose blending | `src/engine/animation` | layers |
| Layers, sources, fades, weighted sets, root motion, events | `src/engine/animation` | animation controllers, abilities |
| Controls: aims and root frames | `src/engine/animation` | evaluation |
| The three phases and the publication | `src/engine/animation` | the world's tick, the geometry feed |
| Animation controllers of Bullet Witch's characters, which read each kind's facts | `src/game/characters`, beside each kind's character controller | animation |
| Writers of clips, clip sets and rig configuration | `tools/content_converter` | the player's first run, the project side |

## Boundaries

Above: the animation controllers, which decide what plays for continuous
motion, the abilities, which play the clips they hold, and the character
controllers, which decide what a character does and whose state the
animation controllers read.
Below: content, which holds what is played, and the platform's tasks, which
run evaluation. Beside: the world, which orders the tick, owns each
character's transform, passes on the drawn note and places things on
bones; the [scene](scene.md), which alone decides what was drawn and
reports it to the world, and of which animation reads nothing; the
geometry feed, which takes the published pose as given, binds the weight
tracks that name its shape targets, and decides nothing about what plays;
the [material system](materials.md), which binds the weight tracks a
mesh lists to parameters;
movement, which takes root motion and
decides where the character goes. Which clip plays when, cutscene
timelines, what an event does, and how a character is moved are outside
this document.

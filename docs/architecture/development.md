# Development

The components a development tool composes and a game build does not
contain: the console variable registry and the preview scene. Release and
MinSizeRel builds have neither.

## Invariants

1. A registry is owned by the composition that makes it: no global, no
   static registration. It is used from the main thread only and outlives
   every registration made in it.
2. A registration is a variable (bool, 32-bit integer or float, with a
   default, help text and an inclusive range) or a command. It lives as
   long as the object that declares it; destroying it unregisters it and
   drops its queued edits.
3. An edit is checked when it is made. A refused edit names its error and
   the name, and changes nothing, queued edits included.
4. Edits take effect at the composition's commit, once a frame, in the
   order made: assignments first, the later over the earlier; then one
   notification per variable whose value changed; then each command, once.
   An edit made during a commit waits for the next.
5. Runtime owners never read a variable's name. The composition reads the
   committed values and hands its owners ordinary typed options.
6. The preview scene owns one world, one physics scene with a floor, the
   wind sources its participants drive, one character, a fixed light and
   exposure. A game's parts reach it through participants and an animation
   policy; it names no game.

## A frame of the dev viewer

```mermaid
flowchart LR
  Keys[Keys] --> Registry[Registry edits]
  Script[Script set and command lines] --> Registry
  Registry --> Commit[Commit, once a frame]
  Commit --> Options[Preview options: wind, rig simulation, gravity scale, carry push]
  Commit --> Playback[Playback: pause, dilation, one step]
  Commit --> Effects[Reset, gust start or cancel]
  Options --> Preview[Preview frame]
  Playback --> Preview
  Effects --> Preview
  Preview --> Snapshot[Snapshot]
  Snapshot --> Title[Window title]
  Snapshot --> Sidecar[State sidecar beside each dump]
```

| Switch | Effect |
|---|---|
| wind | the game's wind reaches the rig; its clock runs either way |
| gust | one gust along the idle direction; false again when it ends |
| carry push | the rig's space velocity and acceleration push alone |
| simulation | the rig simulated; turned on again, it is reset at the current pose and sits out that tick |
| gravity scale | a multiplier of each body's authored gravity |
| pause | no simulation tick; camera, drawing and switches stay live |
| time dilation | scales the running frame's real step, above 0 and at most 1 |
| step | while paused, one tick of the fixed step; refused while running |
| reset | the character at its spawn, histories cleared, switches kept, the camera reset and framed |

## Components and ownership

| Component | Lives in | Consumed by |
|---|---|---|
| Console registry | `src/engine/development` | tools |
| Preview scene, character, camera | `src/engine/development/preview` | tools |
| Switch registrations, title, sidecar | `tools/dev_viewer` | the dev viewer |

## Boundaries

Below: the [world](world.md), [characters](characters.md),
[animation](animation.md), [physics](physics.md) and the renderer, which
the preview composes and which know nothing of it. Above: tools. The
registry depends on the standard library alone.

# Turnover, 2026-12-08

What stands where after the animation branch merged into main, and what waits on a decision. The architecture
documents in `docs/architecture/` remain the design; this file is status only and goes stale with the next turnover.

## Building

```
cmake -S . -B build-game-loop -DCMAKE_BUILD_TYPE=Debug \
  -DBW_GAME_DATA=<game install> -DBW_CHARACTER_EXPORTS=<character_pipeline folder>
cmake --build build-game-loop -j
ctest --test-dir build-game-loop
```

The two paths are machine-local (`research/local.md`, keys `game_data` and `character_pipeline`). Without them the
tests that cook PW0 from the exports are not registered.

At this merge: 0 warnings, ctest 423 of 423 passed, one test disabled (`dev_viewer.image_unchanged`), 18.5 s.

## In the tree

| Area | State |
|---|---|
| Animation | Merged as work in progress, not as a finished slice. Clips, rigs, the sampler, the exported-character cook and its readers, cooked format 24. The cloth module is removed. Plan, test list and review state: `research/slices/animation/plan.md` in the main checkout. |
| Physics | One scene of bodies with traces, sweeps and overlaps on the solver library behind the physics contract. Stage collision is converted. The camera is pushed in by what blocks it. |
| Input, world tick, controller, camera | Merged before this branch; carried through unchanged. |
| Dev viewer, phase 1 | `tools/dev_viewer` on `src/engine/development`, compiled out of release. Open: a reset with no teleport resets the rig from the previous frame's deformed pose instead of a clean evaluation, so a paused reset can keep the skirt's deformation. The View binding is closed in code, but no frame shows it working yet. |
| Skirt and hair in the engine | Known wrong: the skirt panels stand out like boards while she runs. To be replaced by what the external work below settles. |
| Citations | Stripped at this merge. The removed lines are kept in `research/slices/animation/stripped-citations-2026-12-08.txt`; the cited tree is commit 8cee37f. Left as they are: four input keys of the content converter named after the external editor (in `curve_clip` and `secondary_import`, and one test string). They are keys of files the external pipeline writes, so renaming them means changing that pipeline in the same step. |

## Outside the tree

Two keys in the main checkout's `research/local.md` locate this work: `character_pipeline` (scripts, briefs, reviews,
captures and a companion turnover that names the tools) and `editor_project`.

- **Character pipeline.** Game files go through the external tools to exported characters and clips. It works for all
  six characters and their clips.
- **Hair.** Runs on a bone-chain physics node in the editor. It is kept on that node. No pass has judged the hair on its
  own frames.
- **Skirt.** Moved from the bone-chain node to a cloth simulation with collision bodies on the legs and hips.
  - Phase 1, proxies, binding and colliders at bind, stand, walk and dash poses: passed on PW0 to PW3.
  - Phase 2, first motion pass, stand only. The cloth starts once at bind, settles, blends to the clip and plays with no
    further reset.
    - PW2 and PW3 pass on the frames.
    - PW0 fails: the skirt goes up to 1.9 cm into the calves and boots, because the calf colliders sit 1.4 cm or more
      inside the leg surface. Its long panels also sway slowly.
    - PW1 fails: a 1.2 cm gap at the waist seam under the right hip belt. The seam's vertices ride fully free cloth
      while the piece they are sewn to follows the skeleton.
  - Walk and dash have not run.

## Waiting on a decision

1. **Skirt rework.** The reviewer proposes three changes, the same on all four outfits:
   - pin where the skirt actually joins the skinned pieces, including seams between material sections;
   - refit the leg colliders to cover the body surface the skirt must clear;
   - rebuild the cloth maps from those pins.

   Stand then runs again before walk and dash. Refitting the colliders reverses the keep-shapes-inside-the-body rule
   that broke the first cloth attempt, so it needs its own bind check.
2. **Bringing skirt and hair into the engine.** Not started. It depends on item 1.
3. **Finishing the animation slice.** It merged as work in progress; what remains is in its plan.
4. **Dev viewer reset defect.** Evaluate the clean pose before a reset with no teleport.

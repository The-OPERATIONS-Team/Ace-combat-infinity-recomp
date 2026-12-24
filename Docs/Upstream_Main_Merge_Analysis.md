# Upstream main merge analysis

## Scope and safety

Prepared on 2026-12-24 without merging, rebasing, cherry-picking, switching branches, or modifying either branch. The only intended repository change from this analysis is this document.

- main: ed4c978 (v0.9.2, F4 settings menu and optional VR)
- ACI-CN-Dev: 3564a3e (native MLAA hot-loop specialization)
- Merge base: 0df6f93
- Divergence from merge base: main has 11 commits, ACI-CN-Dev has 16
- The working tree was clean before writing this report.

A non-mutating git merge-tree --write-tree ACI-CN-Dev main preview reports five content conflicts and one modify/delete conflict. It does not modify the checked-out branch.

## What upstream main adds

The changes after the merge base form three broad groups.

### Runtime and usability

- Start game.exe directly, create named capture files and report a missing USRDIR at startup. Commits 46afd25 and 0cbc982.
- Add an F4 settings overlay with live video options and persistent settings, plus optional OpenXR VR, VR camera support and many PPU hooks. Commit ed4c978.
- Expand README and example configuration for window modes, anisotropic filtering, render scale below 1.0, capture behavior, DXT decode and VR.
- Add game patches for VR camera/UI tagging, optional VR culling, an optional white-background setting and more explicit frame pacing.

### Rendering, resource use and fixes

- d55be67 restructures much of rsx/vk_draw.c and extracts geometry code into new rsx/vk_geom.inc. It changes vertex decoding, geometry batching, large-buffer upload and streaming behavior, pipeline/shader caches, texture hashing, texture-format controls and image-array handling.
- 5ffc738 improves texture hashing and a P2P listening-socket select path.
- f663ae7 adds frame-rate-dependent terrain/cutscene/menu/subtitle handling and additional game patches.
- 1490776 fixes heat haze persistence.
- e2689ae fixes a hangar emblem issue.

### Documentation and tests removed upstream

- d888f62 deletes Docs/Rendering_Fixes.md, the P2P probe and its integration test, and some README material.
- The current main tree has no stage 01–07 performance notes or test-mlaa.py. Those files are branch-only work and should be evaluated independently, not treated as obsolete just because they are absent upstream.

## Direct merge conflicts

| Path | Conflict preview | Main change | ACI-CN-Dev change | Recommended resolution |
| --- | --- | --- | --- | --- |
| README.md | Content conflict | Project naming, direct-launch instructions, F4, VR, new runtime controls and capture docs | Project workflow, verified performance/config controls and local build context | Start from main's current user-facing documentation. Port still-valid Dev controls and document which settings remain available when F4 is closed or VR is disabled. |
| config.example.ini | Content conflict | F4-owned Video/VR settings, additional renderer options and revised capture settings | Performance defaults and RenderingFixes options, including half-texel terrain correction | Keep the new main Video/VR options. Preserve Dev's tested defaults where main has not explicitly replaced them, while retaining Dev diagnostic/performance switches. Main already enables RSX_TXLHALF when unset. with accurate sections and comments. Verify parser semantics for blank, 0 and missing keys. |
| gen/ppu_rt.c | Content conflict | Settings-driven live frame pacing, scene timing, MLAA white-background hook and VR/menu integration | MLAA SPURS retry/timeout diagnostics, vblank integration, configuration and high-frequency logging changes | Prefer main's settings/UI structure, then port the Dev MLAA retry and diagnostics carefully. Inspect all PPU patches as well as this file. Keep guest-vs-host MLAA semantics explicit and retest disconnects, frame pacing, UI and failed SPURS submission. |
| rsx/vk_draw.c | Content conflict | Large geometry/upload/cache rewrite, terrain-gap handling, shader and texture changes, and multiple rendering fixes | RSX descriptor and draw-state caches, point-sprite/terrain fixes, hash/pipeline work and configuration wiring | Use main's newer geometry/rendering structure as the integration base. Port Dev's proven tree/terrain fixes and descriptor-bind optimization only where their assumptions remain valid. Do not choose either entire file wholesale. Re-run capture comparisons for terrain, point sprites, heat haze, explosions and MLAA. |
| rsx/vk_dres.inc | Content conflict | Layer-aware image copies/blits, VR/writeback support and surface version tracking | DRES atlas cache keyed by source/output write IDs and mode | Preserve main's layer/writeback correctness first. Reintroduce the Dev DRES cache only after proving its keys account for layers, VR and all invalidation/write-version paths. |

The conflict preview also notes a modify/delete conflict for Docs/Rendering_Fixes.md: main deletes it and Dev modifies it. Keep the Dev copy or split its still-current fixes into focused notes. It contains rendering/MLAA diagnostic history that is not replaced by the new README.

## High-risk changes that may auto-merge

No textual conflict does not imply that these changes are independent.

| Area | Upstream change | Dev change | Risk and recommendation |
| --- | --- | --- | --- |
| SPU reservations and waits, gen/spu_rt.c / gen/spu_runtime.h | Adds reservation sequence validation, multi-line park handling, changed-write-only wakeups and an idle event wait | Adds WaitOnAddress, reservation validation, briefly spinning and SPU polling/event optimizations | Review the combined atomic/reservation protocol as one unit. Preserve strong validation and wake correctness, then test MLAA completion, multiplayer, idle CPU and reservation-heavy gameplay. |
| Texture hashing, rsx/vk_draw.c | Wide texture hashing and lazy validation/epoch logic | Particle texture snapshot validation and draw-state/descriptor caching | Check that no large texture is hashed more than required and that snapshots remain correct for writes, render-target aliases, device changes and frame reuse. Benchmark under Release. |
| Frame-rate/scene timing, gen/ppu_rt.c, game/patches.txt | New settings-controlled rate and several guest frame-step patches | Existing unlocked-rate/UI behavior and MLAA patch/retry work | Verify patch addresses/expected instructions against the same generated game version. Test 30/60+ FPS simulation speed, title/menu/cutscene pacing and MLAA completion. |
| MLAA generation, tools/generate.py | No corresponding generator specialization in main | tools/mlaa.py specializes three verified spu_task_a loops and includes a state-equivalence test | This is separable from the renderer rewrite, but depends on exact spu_task_a image bytes and generated-source shape. Keep the hash guard and fallback; rerun the test after generation and the final Release build. |
| gen/config.c, gen/config.h, settings | Main adds configuration persistence and runtime setting storage | Dev adds tuning/optimization groups and tested defaults | Reconcile lookup precedence, config writes and default values. Confirm F4 saves do not drop Dev-only keys or rewrite local secrets. |
| game/patches.txt | Adds many frame pacing, white-background and VR patches | Carries Dev's earlier game behavior patches | Check duplicate addresses and expected opcodes before combining. Each patch must be valid for the exact EBOOT/version. |
| rsx/vk_xfer.inc | Adds array-layer-aware blits/copies and new surface version writes | Dev has surface-version/DRES cache assumptions and existing transfer behavior | Validate copy regions, write IDs and cache invalidation for non-VR and VR paths. Exercise capture/replay and writeback. |
| SPU lifter, src/spu_lift.cpp | No upstream change after the common base | Dev expands tests for SPU dispatch and adds MLAA codegen at generation time | Carry Dev's lifter and generator additions forward; run both dispatch and MLAA tests after regeneration. |

## Areas with little or no direct overlap

- gen/settings.c/.h, rsx/menu.*, rsx/overlay.*, rsx/vr.*, rsx/xr.* and rsx/vk_vr.inc are new upstream functionality. No Dev equivalent exists. Bring them in, then validate their dependencies and startup behavior.
- Standalone-launch and missing-USRDIR diagnostics are upstream usability improvements. They should coexist with the local configuration workflow after paths are reconciled.
- Main's added hangar-emblem fix has no corresponding Dev patch. The heat-haze fix is already in main and needs no separate port. Retain both unless rendering tests find a regression.
- Stage 05 and stage 06 were rejected experiments. Their reports remain useful historical notes. Stage 04 and 07 contain measured Dev optimizations that deserve a post-merge benchmark rather than unconditional retention.

## Suggested integration order after approval

1. Preserve the current ACI-CN-Dev tip and integrate main's standalone launch, capture, settings and VR additions.
2. Resolve README/config first so runtime settings have an unambiguous source of truth.
3. Merge PPU scheduling and SPU reservation/event changes. Run reservation, MLAA and frame pacing tests before rendering work.
4. Adopt main's renderer base and port verified Dev fixes one at a time. Rebuild and test after each group.
5. Restore performance and rendering documentation plus valid regression tests. Decide separately whether upstream's older P2P tests should remain removed.
6. Regenerate game sources, run code-generation tests, build Release and compare captures. Then test the actual main menu and a flight scene before accepting measured-performance claims.

## Commands used

~~~powershell
git status --short --branch
git merge-base ACI-CN-Dev main
git log --reverse --oneline (git merge-base ACI-CN-Dev main)..main
git diff --name-status ACI-CN-Dev..main
git merge-tree --write-tree ACI-CN-Dev main
~~~
## Merge outcome

After the review, integration of `main` at `ed4c978` into `ACI-CN-Dev` at `988f196` was authorized. The sections above describe the pre-merge assessment.

- Adopted upstream F4 settings, optional VR, frame pacing patches and renderer architecture. Kept upstream's default-on half-texel correction, tree point sizing and heat distortion fix. `RSX_TXLHALF` and `RSX_PSIZEMAX` read from `[RenderingFixes]` first, falling back to `[Advanced]` for missing entries.
- Used upstream layered copies and writeback in `vk_dres.inc` and `vk_xfer.inc`. The old transfer code referenced the removed `Surf.write_id` and `g_surface_write_id`. Left out the dependent DRES cache and the older draw state and descriptor caches.
- Retained Dev SPU scheduling options, event logging controls, MLAA retry diagnostics, hash-guarded MLAA specialization, and performance and rendering notes. Accepted the upstream P2P listening descriptor fix and removal of the old P2P tests.
- For separate output directories, `tools/generate.py` synchronizes project build files, runtime sources and headers including settings, VR, PPU, SPU and networking. The default `gen/` output skips this step to avoid copying files onto themselves.

Regenerated game sources and built Release `game.exe` and `rsxreplay.exe`. Verified the tracked runtime files in the build tree and the Release example configuration against the repository. SPU dispatch and all three MLAA loop equivalence checks passed. Main menu, F4, flight visuals, multiplayer, VR and frame times remain unverified on the merged build. Historical benchmarks are for reference only.

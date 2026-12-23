# Tree sprites, terrain displacement, and SPU MLAA

These fixes apply to the Vulkan renderer and the recompiled PS3 runtime in
ACI-CN-Recomp. Guest addresses below refer to the NPUB31347 build of
*Ace Combat Infinity*. The MLAA addresses also depend on the firmware module
layout used during recompilation.

| Symptom | Where the failure occurs | Fix |
| --- | --- | --- |
| Nearby trees appear to shrink or float as the aircraft approaches | Point size at rasterization | Scale the shader output and use the device limit (`c78cb08`) |
| The visible ground flattens or diverges from collision and tree placement | Vertex texture lookup | Sample terrain grid texels at their centers (`08aab5c`) |
| The picture freezes while the renderer waits for label offset `0x820` | SPURS job submission and completion | Validate PPU reservations and retry rejected MLAA jobs (`2f0c86c`) |

## Tree sprites at close range

The game draws trees as point sprites. In the captured draw, the point sprite
state was `0x00020001` and vertex program `3eb39732` wrote the projected size
to `o[6].x`. The program computes a distance from the camera and multiplies
the tree's size factor by its reciprocal. For a given tree and projection,
halving the distance should approximately double its height on screen.

The translator used to clamp the result to 63 pixels. Once a tree reached
that threshold, its center continued to move with the projected scene while
its height stopped growing. A tree that should occupy 126 pixels occupied
only half that height. Its bottom edge could then appear above the ground.
The threshold depends on the tree size and projection, so nearby and distant
trees could look different in the same frame.

[Device creation](../rsx/vk_present.c) enables Vulkan `largePoints` when
available and records `pointSizeRange[1]`. [Pipeline creation](../rsx/vk_draw.c)
passes the effective limit and the target's vertical scale to the
[vertex translator](../rsx/vp_spirv.c). Vulkan measures point size in
framebuffer pixels. Scaling the viewport alone does not scale this value.

```text
scale_y = actual_render_target_height / guest_render_target_height
PointSize = clamp(o[6].x * scale_y, 1.0, effective_limit)
```

Using the actual target height accounts for targets kept at native resolution.
The pipeline cache key includes the render scale. The translator emits a
one-pixel point when the shader omits the size output or the device lacks
large-point support. A finite device limit can still cap very large sprites.

**Verification.** Low-altitude flight testing confirmed that approaching
trees regained their expected size. At 1×, a distant-scene replay produced
identical pixels before and after the fix. The 2× replay also completed.
For an A/B check, set `RSX_PSIZEMAX = 63` and repeat the same approach,
then clear the value to restore the device limit.

## Terrain displacement and collision alignment

The vertex shader reads a height grid to displace the visible terrain.
Coordinates on a texel boundary can select an adjacent height or blend
neighboring heights, depending on filtering. This changes the rendered
surface independently of the collision data. The discrepancy was especially
visible where trees followed a hillside over apparently flat ground.

With `RSX_TXLHALF` enabled, [vtex_half_texel_mask](../rsx/vk_draw.c) checks
each of the four vertex texture units. A unit qualifies when its base format
is scalar X32F (`0x9c`) and **both** dimensions are at least three with
`dimension - 1` a power of two. A 129-sample axis, for example, spans 128
grid intervals. This is a heuristic based on the game's displacement maps.

For each qualifying `TXL` instruction, the [SPIR-V translator](../rsx/vp_spirv.c)
queries the bound image size at mip level zero and adds half a texel in
normalized coordinates. The sample still uses the LOD supplied by the game.

```text
u_sample = u + 0.5 / width
v_sample = v + 0.5 / height
```

The per-unit mask is part of the pipeline cache key. This lets the same
vertex program use different sampling behavior as texture bindings change.
In particular, the 64×64 four-component tree lookup pages (`0x9b`) retain
their original coordinates. Applying a global offset to every vertex texture
would also shift those lookups.

**Verification.** In-game testing confirmed terrain alignment with the
correction enabled. To check a regression, fly low along a steep slope and
compare the terrain silhouette, tree bases, and collision height. Check the
same slope from a distance where the tree size cap cannot affect the result.

### Renderer settings

Use these entries in the existing `[Advanced]` section of `config.ini` and
restart the executable after editing.

```ini
[Advanced]
RSX_TXLHALF = 1
RSX_PSIZEMAX =
RSX_POINTDBG =
```

The terrain correction is opt-in. Clear `RSX_TXLHALF` to disable it.
The [configuration parser](../gen/config.c) treats any nonempty value,
including `0`, as present for this switch and `RSX_POINTDBG`. Set
`RSX_POINTDBG = 1` to log inputs and constants for the first eight point
draws. `RSX_PSIZEMAX` accepts a numeric cap in rendered pixels from 1 up
to the device limit.

## SPU MLAA stalls

Morphological anti-aliasing (MLAA) runs as a group of SPU jobs. A user
interrupt invokes guest handler `0x461448`. Its submission loop at
`0xACA070` calls the SPURS import at `0xACA0B4` for each job. The RSX
command stream waits for the request's sequence number in a label before
continuing. A successful return from the callback alone cannot satisfy that
wait.

### Evidence from the stalled frames

Both logs showed an enabled callback and four submission **attempts**.
Jobs 0–2 returned zero. Job 3 returned `0x80410905`, the completion word
remained zero, and the label was one sequence behind after 250 ms.

| Frame | Observed label at offset `0x820` | Expected label |
| ---: | --- | --- |
| 6,439 | `0x1842` | `0x1843` |
| 11,327 | `0x2BCC` | `0x2BCD` |

IDA analysis of the guest loop showed that it advances the job index
regardless of the return code. In the recompiled SPURS implementation,
the mask check at `0x1E012748` can return `0x80410905` without setting
the requested signal bit. That leaves a job outstanding. The logs establish
the rejection but do not capture the exact interleaving that caused it.

### Reservation validation

SPURS uses several masks in a single 128-byte reservation block. The PPU
loads one word with `lwarx`, reads neighboring masks, then attempts a
conditional store with `stwcx.`. The old implementation checked the saved
value of the target word. An SPU could update neighboring masks while that
word retained its original value, allowing the PPU to accept a decision
based on inconsistent state.

The [PPU context](../gen/ppu_runtime.h) now records the effective address
and the sequence number of the lock stripe covering the reservation.
The [atomic helpers](../gen/spu_rt.c) check validity, address, sequence,
and the original value under the stripe lock. If a tracked write intervenes,
the conditional store fails and the guest loop rereads the masks. The same
check covers `ldarx` and `stdcx.` for 64-bit operations. Unrelated blocks
that share a stripe can cause an extra retry.

### Recovery after a rejected submission

The [call-site patch](../game/patches.txt) routes the original import through
[`ppu_mlaa_submit`](../gen/ppu_rt.c). For a recognized MLAA request, the
wrapper retries only the job that returned `0x80410905`. It restores the
caller's table-of-contents register, chain pointer, job ID, and link register
before each call. Previously accepted jobs remain queued exactly once.

The first four retries yield to another thread. Later retries sleep for
1 ms. The wrapper stops starting retries after 250 ms measured from the
start of the request, so all jobs share the budget. SPU processing still
produces the completion word and label. A persistent rejection can still
stall the game. The runtime records the final status and retains the
`mlaa-hang-<pid>.log` diagnostics beside the executable.

**Verification.** An isolated fault-injection build exercised a neighboring
write during job 2 and forced the first submission of job 3 through the
rejection branch. Over 600 frames, all 503 logged job 3 rejections recovered
on the first retry without a label timeout. The release executable then
completed 12,000 offline frames with a 120 FPS cap and no MLAA timeout.
These runs covered offline execution. Online sessions were outside the test.

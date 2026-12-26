# 04. RSX draw setup

## Decision

Keep both changes in [vk_draw.c](../../rsx/vk_draw.c). The combined path reduced mean main-menu frame time by 0.165 ms (1.6%) and FIFO render time by 0.215 ms (6%). All eight paired cycles favored the combined path on mean frame time. P99 increased by 0.312 ms and average process CPU use rose slightly. The test supports a small throughput improvement. It does not establish a reduction in stutter or total CPU use.

## Implementation and boundaries

- The previous descriptor lookup hashed 292 bytes sequentially on every draw. Mix 37 full words instead, including all 16 fragment views and samplers, four vertex views and the fragment constant range. Check the entire key on a hash match. The extra 2,048 keys cost 592 KiB. Preserve descriptor pool generation invalidation and allocation failure handling.
- The uniform buffer, point buffer and vertex sampler stay fixed during pool use. If their lifetimes change, add them to the key or invalidate the table. Dynamic offsets can change on every draw, so both are compared alongside the descriptor set at bind time.
- Reuse the graphics pipeline, descriptor binding, viewport and scissor within a single render pass. The draw pipelines share a layout and use dynamic viewport and scissor. A new pass clears the remembered state. Continuing the same pass preserves it. Command submission ends the pass, as do the auxiliary resolve paths in vk_dres.inc. Future code that issues independent binds inside a draw pass must invalidate that state.
- Vertex and index buffer commands, uploads, draw order, SPU MLAA and guest timing are unchanged.

## Main-menu comparison

Windows x64 Release based on 0605cd6, NPUB31347, 2x rendering, terrain half-texel correction enabled. Keep Online Co-op selected in the foreground after dismissing both notices. Exclude the title, login and transitions.

In a temporary instrumented build alternate baseline, key, both, bindings, bindings, both, key, baseline every 256 flips. Repeat eight times. Drop six initial intervals per block for frame statistics (4,000 per variant). FIFO and process counters cover complete blocks. Use the existing FIFO busy and acquire counters and divide process CPU seconds by elapsed seconds for equivalent cores. All times below are milliseconds.

| Variant | Mean | Median | P95 | P99 | FPS | FIFO render | Acquire | Cores |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline | 10.216 | 10.051 | 11.903 | 15.005 | 97.88 | 3.611 | 4.362 | 6.80 |
| Key | 10.117 | 9.984 | 11.628 | 13.190 | 98.85 | 3.470 | 4.351 | 6.84 |
| Bindings | 10.090 | 9.990 | 11.683 | 14.147 | 99.11 | 3.480 | 4.348 | 6.99 |
| Both | 10.051 | 9.963 | 11.702 | 15.317 | 99.49 | 3.396 | 4.358 | 6.91 |

All variants shared the larger cache entries. The control used byte hashing and cleared remembered bindings before each draw to force all commands. This approximates the original code and includes some extra bookkeeping. The mode switches and CSV instrumentation are absent from Release.

## Release verification and rollback

Build game and rsxreplay with the Release configuration. In a separate run of game.exe at the same menu, four complete five-second windows reported 96.0, 91.6, 96.2 and 94.4 flips/s. There were no logged timeouts or descriptor pool exhaustion. Use the paired run above for estimating the change. Live flight performance remains unmeasured.

Run the previous and current rsxreplay.exe with SDL3.dll in separate working directories, each with an empty out directory. Pass the same absolute capture.rsxc path to each and use this local config.ini.

~~~ini
[Video]
RenderScale=2
[Advanced]
RSX_TXLHALF=1
RSX_DRAWPROF=1
RSXSHOT=200
REPLAY_ONCE=1
REPLAY_SPEED=0
REPLAY_HOLD=0
~~~

Both runs reached frame 579 of 580. All 49 BMP names and SHA-256 digests matched, including the saved presentation image and render target dumps. The presentation image is overwritten at each interval, so this comparison only covers the retained snapshots.

To roll back this stage, revert its commit and rebuild both targets. No configuration or cache migration is needed.

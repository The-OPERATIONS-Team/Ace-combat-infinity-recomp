# 06. Vertex uploads and texture reuse

## Scope

The existing vertex texture path in [vk_draw.c](../../rsx/vk_draw.c) compares CPU snapshots when available. A texture address can be reused for different content, and render target aliases can change between draws. Keep that validation and all attachment tracking intact. The experiment focuses on redundant CPU work before vertex uploads.

After primitive expansion, the renderer scans indices for the vertex range, builds a first-use order and uploads compact indices. A repeated mesh can reuse the mapping even as its attributes animate. Compare **all** expanded indices after base bias and restart handling. A sampled hash using count, first, middle and last selects a bucket only. Store the minimum, maximum, ordered vertex IDs and remapped 16-bit indices. Fetch attributes from current memory on every draw. Never retain a mapped Vulkan ring offset across frames.

## Main menu

Windows x64 Release based on 706cfa0, NPUB31347, 2x scale, SPU MLAA. Select Online Co-op in the foreground after dismissing both notifications. In a temporary build alternate the original path and a 256-slot direct-mapped table for 32 to 4096 expanded indices (about 10 MiB). Switch every 256 flips in ABBA BAAB cycles. Report 64 blocks, excluding the first six intervals per block for frame statistics. FIFO times and equivalent process CPU cores use whole blocks. Times in ms.

| Mode | Frames | Mean | Median | P95 | P99 | FPS | FIFO render | Acquire | Cores |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 8000 | 10.141 | 10.037 | 11.791 | 13.160 | 98.61 | 3.518 | 4.403 | 6.915 |
| Cached | 8000 | 10.149 | 10.052 | 11.750 | 12.845 | 98.53 | 3.516 | 4.406 | 6.962 |

The cumulative counter rose from 285,238 hits in 400,000 attempts to 1,778,770 in 2,500,000. About 71% of eligible draws hit during this interval. The counters bracket the timing window approximately. Mean frame time was effectively unchanged.

## Flight capture

Replay the same 580-frame RSXCAP2 capture with the [stage 04 settings](04-RSX-draw.md). For correctness, use RSXSHOT=200. For each of three prototypes all 49 retained BMP names and SHA-256 digests matched the original. This checks sampled outputs only. The capture does not certify every terrain, tree, missile or explosion case.

For timing, disable screenshots with RSXSHOT=0, log DP_IDX and DP_VFETCH per frame, divide ticks by 10,000 for milliseconds and discard 20 warmup frames. Run candidate, original, original, candidate in separate replay processes. Each row averages two runs per build. These are CPU section times with profiling enabled. The capture excludes live simulation and SPU scheduling.

| Experiment | Original index | Original fetch | Candidate index | Candidate fetch | Combined change (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 256 slots | 0.5573 | 0.6706 | 0.4837 | 0.8197 | +0.0755 |
| Specialized streams | 0.5504 | 0.6629 | 0.5560 | 0.7146 | +0.0573 |
| 128 slots | 0.5545 | 0.6597 | 0.4893 | 0.6981 | -0.0268 |

The second prototype used fixed-width copies for 8-byte float pairs and 4-byte colors and separate 32-bit and 16-bit loads for 6-byte short vectors. It used the original index path. The third reduced the limit to 2048 indices and copied the cached order back to the original scratch array. Its combined times were 1.1620 and 1.2127 ms. The spread exceeded the average saving. Changing both capacity and order storage prevents attributing the difference to either alone.

## Decision

Keep the original implementation. The large table cost more CPU time in replay, and the small table needs stronger evidence before adding 2.5 MiB of state. The specialized loops also failed to improve measured time. Only the large table was tested in the live menu. No live flight timing was collected. The experiments ran in isolated binaries and require no production rollback.

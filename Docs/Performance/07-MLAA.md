# 07. Native CPU loops inside the SPU MLAA task

## Selection and scope

Use [the generator](../../tools/generate.py) with the verified NPUB31347 spu_task_a image in game/spu_lifts.csv. A separate profiling build counted visits to targets of backwards conditional branches in this task. After entering Online Co-op in the main menu, 258 million visits were recorded in per-thread batches. The most frequent entries were 0x98e0 (94.73 M), 0x7f48 (80.41 M) and 0x82d0 (40.02 M). Counts estimate iteration frequency only. RSX acquire time includes synchronization and other work.

[mlaa.py](../../tools/mlaa.py) extracts the three single-entry loops from the generated sparse body. Each native function reads the referenced 128-bit registers into locals, runs the original operations in order and writes the registers back once on exit. This separates the register values from potentially aliasing local-store writes for Clang. Existing SIMD helpers handle shuffles and big-endian loads and stores. Local store remains separate from the register file. Pitch, edge addressing and overlapping stores follow the original instruction sequence.

The original full dispatcher still supports entry at interior PCs. A changed image, an interior branch target or an unexpected context access prevents specialization. SPURS scheduling, DMA, completion words and RSX labels remain under the original job. This stage accelerates inner loops only. A whole-frame host MLAA implementation remains out of scope for these measurements.

## Verification

From a developer shell run the following after generating sources.

~~~powershell
python tests/test-mlaa.py Build/Temp/generated/spu_body_spu_task_a.c Build/Temp/clang-22/Library/bin/clang-22.exe
~~~

The test compares each native function to the corresponding full-dispatch instructions. All 3,072 cases matched across 128 registers and the complete 256 KiB local store. Inputs include randomized register values, coincident addresses, addresses at the end of local store and 1 through 128 iterations. The test also checks rejection of unsafe control flow. It passed with both original and specialized sources.

## Timing

Windows x64 Release based on 64e34f3, NPUB31347, 2x scale, Online Co-op selected in the foreground with no popups. A separate temporary executable alternated the original and native loops every 256 flips in ABBA BAAB order over eight cycles. Drop six intervals per block for frame statistics. FIFO and CPU figures cover whole blocks. Times are milliseconds and cores are CPU seconds per wall second.

| Mode | Frames | Mean | Median | P95 | P99 | FPS | Render | Acquire | Cores |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 8000 | 10.236 | 10.053 | 12.302 | 14.825 | 97.70 | 3.559 | 4.388 | 6.900 |
| Native loops | 8000 | 10.018 | 9.742 | 11.835 | 13.901 | 99.83 | 3.535 | 4.185 | 6.924 |

Mean frame time fell by 0.218 ms and improved in seven of eight cycles. Acquire time improved in all eight. Process CPU use rose slightly. The timing build retained a mode check at loop entry. The production generator emits a direct call.

The rebuilt Release executable reached the same menu. Four complete five-second windows reported 94.0, 94.6, 94.2 and 95.2 flips/s with acquire at 4.1 to 4.2 ms. No timeout was logged. Use the same-process comparison for the estimated gain. Flight and extended multiplayer sessions remain untested.

To roll back, revert the stage commit, regenerate spu_task_a with the original lifter and rebuild game. No configuration change is required.

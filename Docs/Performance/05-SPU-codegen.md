# 05. SPU code generation for spu_run_ss

## Candidate

Use the existing sparse dispatch generator for spu_run_ss as well as spu_task_a. This experiment changes one additional body. The scheduler runs repeatedly across worker threads. Reducing the number of labels whose addresses escape gives Clang more freedom to keep intermediate results in registers. Sparse dispatch retains the full image as a fallback for an indirect branch or resume inside a block.

The 8,704-byte image at guest address 0x1e021480 matched the spu_run_ss row of game/spu_lifts.csv. The original lifter reproduced the existing source. The sparse table contains 189 populated entries out of 2,176. Its length stays constant to preserve direct indexing by PC. The second body increases build cost.

## Measurement

Windows x64 Release at 48d2217, NPUB31347, 2x scale, SPU MLAA and all previous optimizations enabled. Enter the main menu, dismiss the notifications and keep Online Co-op selected. Ignore all earlier intervals.

In a temporary build, choose the full body (A) or sparse body (B) on entry to spu_run_ss. Keep the mode for 256 flips, rotating through ABBA BAAB. The measured window starts halfway through the sequence. Both modes share one process and all other generated code. Discard the first six frame intervals per block. Report aggregate FIFO counters and process CPU time over whole blocks. A core represents one CPU second per wall second. All timings are in milliseconds.

| Window | Mode | Frames | Mean | Median | P95 | P99 | FPS | Render | SPU acquire | Cores |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| First | Full | 4000 | 10.071 | 10.026 | 11.718 | 12.806 | 99.30 | 3.465 | 4.341 | 6.969 |
| First | Sparse | 4000 | 10.037 | 10.018 | 11.676 | 12.666 | 99.63 | 3.468 | 4.315 | 6.928 |
| Second | Full | 4000 | 9.944 | 9.929 | 11.305 | 12.492 | 100.56 | 3.430 | 4.270 | 6.915 |
| Second | Sparse | 4000 | 10.034 | 10.009 | 11.708 | 12.882 | 99.66 | 3.469 | 4.320 | 6.950 |
| Combined | Full | 8000 | 10.007 | 9.986 | 11.596 | 12.683 | 99.93 | 3.448 | 4.306 | 6.942 |
| Combined | Sparse | 8000 | 10.036 | 10.014 | 11.690 | 12.784 | 99.64 | 3.469 | 4.318 | 6.939 |

## Decision and verification

Retain the original full dispatch for spu_run_ss. The small gain in the first window reversed in every eight-block cycle of the second. Per-thread checkpoints every 65,536 sparse calls reported zero fallbacks through the last recorded checkpoints. Counters omit the final partial interval and add some overhead to the candidate. These measurements show no reliable speedup. Flight was not tested.

Two standalone Clang 22 compilations at the generated Release flags (-O2, x86-64-v3) took 6.871 and 6.854 seconds for the full version versus 8.384 and 8.353 seconds for the candidate. The object grew from 158,079 to 270,634 bytes.

To reproduce, temporarily extend the blocks condition in src/spu_lift.cpp to include spu_run_ss, rebuild spu-lift and regenerate the image at base and entry 0xa00. Run python tests/test-spu-dispatch.py SPU_LIFT CLANG from a developer shell with the two executable paths. The synthetic test covers indirect jumps, normal and relocated continuations and the image boundary. It passed for the prototype and the restored generator. Restoring the original condition and rebuilding the tools reproduced the existing Release source. No production rollback is required.

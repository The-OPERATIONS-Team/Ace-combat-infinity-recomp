# 02. SPU reservation polling

The GETLLAR idle detector computes a serial tag over 16 words on every 128-byte snapshot. The profiler observed millions of calls per second in the title scene. This count motivates an experiment and does not measure the gain in flight.

Compare each thread-local snapshot against the previous bytes at the same direct-mapped slot. Keep the existing address check, shared idle counter, post-wake resampling and trace tag format. Never compare live guest RAM outside the reservation sequence check. Keep the actual PUTLLC reservation checks independent of the idle heuristic.

Compare the two paths at both scheduling priorities. Verify changed bytes, address collisions, repeated reads and resets before enabling a new default.

## Main-menu result

The temporary prototype used a 16-slot, 128-byte-per-slot cache in each worker. A synthetic stream of 1,000,000 snapshots matched the original detector, including byte mutations, slot collisions, resets and repeated reads.

See [the scheduling report](01-SPU-scheduling.md) for the shared four-way experiment and baseline values. The direct comparison path gave the following figures.

| Full bytes | Mean ms | Median ms | P95 ms | P99 ms | CPU cores |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normal | 10.438 | 10.379 | 12.147 | 14.028 | 6.939 |
| Below normal | 10.409 | 10.178 | 12.093 | 14.654 | 6.926 |

At the selected below-normal priority, median frame time moved by only 0.006 ms. P95 and P99 increased, and CPU usage rose by 0.141 cores. The baseline also included a transient game wait. Keep the original detector. This experiment introduced no runtime option or shipping code.

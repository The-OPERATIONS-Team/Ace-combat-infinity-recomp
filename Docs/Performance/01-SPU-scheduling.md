# 01. SPU worker scheduling

Commit 194869c changed the default from below normal to normal. The initial estimate of a 3.9% gain is invalid. The test appended PS3_SPU_PRIO under System, while the previous runtime read SPU_PRIO under Advanced. The short recording also included startup.

Compare the six running SPU workers at priority 0 and -1 in a single process. Set and read back the Windows priority at each mode change. Compare identical polling implementations separately. Keep the production configuration unchanged during the experiment.

The current control is SPU_THREAD_PRIORITY under Optimizations. A value of -1 requests below normal and 0 requests normal.

## Main-menu result

NPUB31347, 2x rendering, 240 FPS limit, Online Co-op selected, both notices dismissed. The timing build cycled through normal/tag, below-normal/tag, below-normal/bytes, normal/bytes and the reverse. All six active workers passed GetThreadPriority checks. Each 256-frame block discarded its first six intervals. Six cycles yielded 3,000 intervals per combination. CPU figures use process time divided by wall time over full blocks.

| Original tag detector | Mean ms | Median ms | P95 ms | P99 ms | CPU cores |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normal | 10.531 | 10.432 | 12.361 | 15.981 | 6.869 |
| Below normal | 10.497 | 10.184 | 11.937 | 14.118 | 6.785 |

The mean difference is small. Below normal had lower tail latency and slightly lower CPU usage in this session. Restore the original below-normal default. No flight result is implied.

The new key now takes precedence even when blank. Separate config probes checked the legacy value alone, an explicit blank and an explicit zero. Each worker reads the immutable setting at startup, avoiding a shared lazy initialization race.

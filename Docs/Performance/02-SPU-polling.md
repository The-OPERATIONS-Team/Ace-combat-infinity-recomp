# 02. SPU reservation polling

The GETLLAR idle detector computes a serial tag over 16 words on every 128-byte snapshot. The profiler observed millions of calls per second in the title scene. This count motivates an experiment and does not measure the gain in flight.

Compare each thread-local snapshot against the previous bytes at the same direct-mapped slot. Keep the existing address check, shared idle counter, post-wake resampling and trace tag format. Never compare live guest RAM outside the reservation sequence check. Keep the actual PUTLLC reservation checks independent of the idle heuristic.

Compare the two paths at both scheduling priorities. Verify changed bytes, address collisions, repeated reads and resets before enabling a new default.

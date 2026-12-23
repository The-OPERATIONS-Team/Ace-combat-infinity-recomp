# 01. SPU worker scheduling

Commit 194869c changed the default from below normal to normal. The initial estimate of a 3.9% gain is invalid. The test appended PS3_SPU_PRIO under System, while the previous runtime read SPU_PRIO under Advanced. The short recording also included startup.

Compare the six running SPU workers at priority 0 and -1 in a single process. Set and read back the Windows priority at each mode change. Compare identical polling implementations separately. Keep the production configuration unchanged during the experiment.

The current control is SPU_THREAD_PRIORITY under Optimizations. A value of -1 requests below normal and 0 requests normal.

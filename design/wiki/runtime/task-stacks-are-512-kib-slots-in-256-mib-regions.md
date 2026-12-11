[Wiki](../index.md) › [Runtime](index.md)

# Task stacks are 512 KiB slots in 256 MiB regions

Verified (`src/runtime/core/context.c`, `src/abi/layout.h`): a task stack is a 512 KiB slot (`MS_STACK_SLOT`) in a 256 MiB region (`MS_STACK_REGION`) reserved without committing; the main task gets its own region. A parked task costs about one stack page plus page tables and records.

- Growth: every cyclic function starts with `depth.enter` (`compiler/mirpass/mir_depth.c`); below the limit it calls `msrt_task_grow(shim, block)` and takes the task's next segment (pooled until the task ends). The cap is the region: 511 segments (`MAX_SEGMENTS`), then a stack overflow fault. Frame walkers follow the chain cell in each segment's top 32 bytes.
- The running segment's bounds and chain cell are per thread. As process statics, two threads wrote each other's segment, the chain formed a cycle and frame capture spun at 100% CPU (#2644). Only write-once values may be process-wide (`task-stack-growth.ms`).
- Guards: Linux 6.13+ uses `MADV_GUARD_INSTALL` (no mapping split); older kernels and macOS `mprotect`, so `vm.max_map_count` (65530) bounds a process near 32k tasks (#2483).
- Windows commits a slot's top pages; committing a guard page sets the thread's `StackLimit` even inside another task's slot, so `ms_sys_commit_guard` saves and restores it, or the next `__chkstk` hits a foreign guard page and exits 0x80000001. A unit test cannot catch this. Windows stack walks use `RtlVirtualUnwind` (#7011), verified only by Windows CI.
- Drop glue of self-referential types calls `msrt_drop_enter` and past 256 nested drops uses a per-thread worklist (a 6,000-deep TOML table died freeing in a promise; `task-deep-drop.ms`). Compiler-written helpers (JSON, equality, format, copy glue) need the same depth check (`task-deep-recursion.ms`).

Apply when: changing stack allocation, context switching, the recursion check, or anything inserted at a function's entry block.
Verify: `ms run bench/perf/tasks/main.ms -- 1000000 sleep` stays under 5 GB; the stack fixtures above. See [bench/perf/tasks/README.md](../../../bench/perf/tasks/README.md).

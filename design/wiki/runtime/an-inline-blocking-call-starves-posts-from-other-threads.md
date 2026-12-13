[Wiki](../index.md) › [Runtime](index.md)

# An inline blocking call starves posts from other threads

Verified (`src/runtime/std/fs.c`, `src/runtime/io/io_services.c`): `ms_fs_run` and `pool_alone` run a file job inline when `ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled()` (every other task is parked on a remote wait), which avoids two thread wake-ups per read (`pargroup` on 2,000 small files 41-50 to 17-21 ms).

Decision (owner, 2026-11-12; #3638 reverted): never widen `ms_task_others_stalled()` to count a joining task or runnable peer; blocking reads inline while other tasks can run delay cross-thread wakes by over 100 ms. Faster file paths must work on Linux, macOS and Windows.

Verify: `pargroup` stays fast without delaying concurrent cross-thread wakeups ([history](../../../bench/perf/suite/results/engineering-history.md)).

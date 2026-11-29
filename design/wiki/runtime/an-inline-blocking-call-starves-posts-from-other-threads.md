[Wiki](../index.md) › [Runtime](index.md)

# An inline blocking call starves posts from other threads

Verified (C runtime, `src/runtime/std/fs_job.c:47`, `src/runtime/io/pool.c:90`): `ms_fs_run` and `pool_alone` run a file job inline when `ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled()` (meaning every other task on that isolate is parked on a remote wait, cutting `pargroup` on 2,000 small files from 41–50 ms to 17–21 ms by avoiding two thread wake-ups per read).

Decision (owner, 2026-11-12; #3638 reverted): never widen `ms_task_others_stalled()` to treat a joining task or runnable peer as stalled, because running blocking disk reads inline while other tasks can run delays cross-thread wakes by >100 ms. Faster file paths must work across Linux, macOS, and Windows.

Apply when: changing `ms_fs_run`, `pool_alone`, or `ms_task_others_stalled()`.
Evidence: `src/runtime/std/fs_job.c:47`, `src/runtime/io/pool.c:90`, [engineering history](../../../bench/perf/suite/results/engineering-history.md).
Verify: `pargroup` stays fast without delaying concurrent cross-thread wakeups.

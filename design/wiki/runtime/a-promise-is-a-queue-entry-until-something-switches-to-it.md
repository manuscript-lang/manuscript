[Wiki](../index.md) › [Runtime](index.md)

# A promise is a queue entry until something must switch to it

Verified (2026-11-23, `design/proposals/fast-tasks-and-promises.md`): `promise(fn)` queues at every thread count; a waiter runs an unstarted entry on its own stack, and at one thread `start_queued` starts queued entries as tasks on the next switch away.

- **Wakes & timing:** A start wakes a thread only when no thread is looking (`ms_workers_nudge`, `asleep` bitmask, seq-cst queue/looking counts); entries take no clock read on push (`ms_queue_steal`/`ms_queue_oldest` date on first look; stress mode pushes pre-aged entries).
- **Queue & atomics:** Owner pushes (`tail` seq-cst store) and removes by CAS on entry id without the queue lock; thieves take under the lock. Avoid unnecessary locked instructions (`atomic_fetch_add`/`exchange`) on single-writer thread fields.
- **Rows, results, & sites:** Scheduling files compile as `UNITY_GROUP scheduling` (`cmake/targets/runtime.cmake`); results ≤ 3 words live inline in the row; `promise` takes `site String = caller_frame()` (`lower_default.c`) for `task started by:` fault lines with zero stack walk; taken/retired rows never reuse ids.
- **Descriptor waiters:** Non-promise fd watchers register via `ms_sched_fd_notify(kind, id, fd, events)`.

Apply when: changing promise start, wait, the unstarted-work queue, worker wakes, or fault start sites.
Evidence: `src/runtime/core/`, `cmake/targets/runtime.cmake`, `design/proposals/fast-tasks-and-promises.md`.
Verify: `bench/perf/async-primitives` at 1 and 4 threads, `promise-tree`, `make leak-check`, `make cancel-sweep`.

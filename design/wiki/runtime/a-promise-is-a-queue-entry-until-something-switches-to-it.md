[Wiki](../index.md) › [Runtime](index.md)

# A promise is a queue entry until something must switch to it

Verified (2026-11-23, `design/proposals/fast-tasks-and-promises.md`): `promise(fn)` queues at every thread count; a waiter runs an unstarted entry on its own stack, and at one thread `start_queued` starts queued entries as tasks on the next switch away.

- **Wakes & timing:** A start wakes a thread only when no thread is looking (`ms_workers_nudge`, `asleep` bitmask, seq-cst queue/looking counts); entries take no clock read on push (`ms_queue_steal`/`ms_queue_oldest` date on first look; stress mode pushes pre-aged entries).
- **Queue & atomics:** Owner pushes (`tail` seq-cst store) and removes by CAS on entry id without the queue lock; thieves take under the lock. Avoid unnecessary locked instructions (`atomic_fetch_add`/`exchange`) on single-writer thread fields.
- **Rows, results, & sites:** Scheduling files compile as `UNITY_GROUP scheduling` (`cmake/targets/runtime.cmake`); results ≤ 3 words live inline in the row; `promise` takes `site String = caller_frame()` (`lower_call.c`) for `task started by:` fault lines with zero stack walk; taken/retired rows never reuse ids.
- **Stolen & remote promises (2026-11-30, `design/proposals/event-driven-concurrency.md`):** `Taken` embeds `MsMail` plus a 3-word inline result buffer attached to `MsTask.taken` (never `_Thread_local`), so stolen completions ride on `MAIL_ENDED` with 1 wakeup instead of 3. `MAIL_STARTED` posts via `ms_isolate_post_quiet` (waking only when `slot->want_cancel != 0`, Dekker-paired with `ms_isolate_want_cancel_add(+1)` + `ms_sched_drain_mail`). `ms_workers_own_beat(queued)` is `0` for `<= 1` item and `MS_WORKER_BEAT_NS` for `> 1` (never 1 ms); `promise_end.c` inlines only provably non-parking ops and guards `ms_token_park` callers outside the scheduler with `ms_sched_can_park()`. Never hold a `uv_mutex_t` across a drop that can park on a token (`net_listen.c` `close_network()` / `track()`).
- **Descriptor waiters:** Non-promise fd watchers register via `ms_sched_fd_notify(kind, id, fd, events)`.

Apply when: changing promise start, wait, the unstarted-work queue, worker wakes, remote promise ops, or cooperative token waits.
Evidence: `src/runtime/core/`, `src/runtime/std/net_listen.c`, `cmake/targets/runtime.cmake`, `design/proposals/event-driven-concurrency.md`.
Verify: `bench/perf/async-primitives` at 1 and 4 threads (and `MS_SCHED_STRESS=1`), `promise-tree`, `make leak-check`, `make cancel-sweep`.

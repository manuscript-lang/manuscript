# Event-driven promises and HTTP runtime

* Status: **Approved** (2026-11-30, main `08b82a8d`; skeptical review: *Approve with changes* — all blocking findings applied; builds on `#7458`, `#7461`, and `#7463` already merged to `main`)
* Authors: Antigravity
* Implementation: `fix/event-driven-concurrency`
* Direction: owner (2026-11-29): remove random sleeps, make promises and HTTP genuinely event-driven and performant while preserving the public API.

## Summary

- Problem: after `#7458`, `#7461`, and `#7463`, the promise scheduler still stalls idle creators for 1 ms (`MS_WORKER_OWN_BEAT_NS`), clamps queued work up to 200 µs (`look.rest_ns`), drops timeout cancels on queued/`Spread` promises before `MAIL_STARTED`, leaks `Spread` assignment counts, pays 5 heap allocations and 3 OS wakeups per stolen promise, spawns a full task per cross-isolate read, allocates $N$ placeholder `Error` values in `wait_all`, and leaves HTTP with a mutex-across-park deadlock in `net_network.c`, an unguarded `submit_and_wait()` park in `http_engine.c`, an unshielded park spin in `http_serve_h2.c` `hand_over()`, and 64 KiB copies inside raw spinlocks during connection stealing.
- Change: fold stolen promise results into `Taken` (single wakeup), post `MAIL_STARTED` quietly with an atomic `want_cancel` guard, remove the 1 ms self-stall and 200 µs clamp, fix `Spread` cancel/accounting, inline provably non-parking remote promise ops + `ASK_WATCH_OUTCOME`, optimize `wait_all`, and fix the HTTP mutex-park deadlock, H2 hand-over shield, and zero-copy stealing.
- Decision requested: approve these internal runtime and stdlib-implementation changes; no language or public stdlib API changes.

## Motivation

Every item below is verified against `08b82a8d`:

- **1 ms creator self-stall & 200 µs steal clamp** (`src/runtime/core/worker.h:21`, `promise.c:779,820-822`): an idle creator with 1 queued promise waits `MS_WORKER_OWN_BEAT_NS` (1 ms) before `run_own()` on `MS_THREADS > 1`; `wait < look.rest_ns` clamps queued work up to 200 µs; `idle_work()` locks each victim twice (`ms_queue_steal` + `ms_queue_oldest`) and scans all 64 slots from index 0.
- **Silent timeout cancel drop & `Spread` count leak** (`src/runtime/core/promise.c:508-534`, `promise_end.c:16-34`, `worker.c:98,148`): `send_work()` fakes `FLAG_QUEUED`, `promise_request_cancel()` ignores `FLAG_QUEUED`, and `assigned[]` increments forever without releasing in `work_ended()`.
- **5 allocs / 3 mails / 3 OS wakeups per stolen promise** (`src/runtime/core/promise.c:202-216,650-713`): `taken_entry()` posts `MAIL_STARTED` (wakeup #1), `ms_promise_put()` allocates a block + `MAIL_DONE` (wakeup #2), and `send_ended()` posts `MAIL_ENDED` (wakeup #3).
- **Cross-isolate task spawns & `wait_all` allocations** (`src/runtime/core/promise_remote.c:123-210`, `src/stdlib/concurrency/promise.ms:368-459`): `ms_remote_serve()` spawns a full task for every foreign read/probe/take/drop and `ms_remote_wait()` takes 2 mail round trips; `wait_all` allocates $N$ `Error("promise: not finished")` placeholders, calls yielding `.done()` on fresh heads, and reverses twice.
- **Remaining HTTP concurrency bugs** (`src/runtime/std/net_network.c:88-122`, `http_engine.c:373-393`, `http_serve_h2.c:348-370`, `http_serve_steal.c:86-105`, `net_conn.c:358-382`):
  - `net_network.c` `track()` calls `sweep()` -> `drop_object()` -> `ms_http_engine_free_client()` -> `ms_token_park()` while holding `uv_mutex_t network->lock` (OS-mutex self-deadlock on the same scheduler thread).
  - `http_engine.c` `submit_and_wait()` checks only `ms_isolate_self() != MS_NO_ISOLATE` (unsafe during teardown / mail drain), ignores `ms_token_new() == 0` (posting uninitialized `uv_sem_t`), and does not loop on `ms_token_park()` (stray wake could pop stack `Done`).
  - `http_serve_h2.c` `hand_over()` parks unshielded (infinite spin if cancelled), and `wind_down()` starts `WRITER_GRACE_NS` before streams finish.
  - `http_serve_steal.c` & `net_conn.c` use raw busy-spin loops, allocate under `from->lock`, and copy up to 64 KiB on connection handoff.

## Detailed design

### 1. Work-stealing scheduler & promise lifecycle (`src/runtime/core/`)

- **Zero-stall idle stealing (`worker.h`, `worker.c`, `queue.h`, `queue.c`, `isolate.h`, `isolate.c`, `promise_wait.c`):**
  - Separate `Queue.tail` onto its own `MS_CACHE_LINE` away from thief `lock`/`head`.
  - Track `max_isolate` (`ms_isolate_bound()`, release-published before `SLOT_LIVE`) so idle scans, `queues_hold_work`, `work_pending`, `ms_isolate_resting`, and `ms_workers_spread_pick` bound loops to active slots.
  - `ms_workers_own_beat(size_t queued)` returns `0` when `queued <= 1`, `MS_WORKER_BEAT_NS` (20 µs) when `queued > 1`, and `MS_WORKER_STRESS_OWN_BEAT_NS` in stress mode.
  - `ms_queue_steal(..., int64_t *oldest_out)` returns `oldest` under the same lock acquisition; `promise_idle_work()` rotates victim cursor, checks own queue first when `own_beat == 0`, wakes up to 2 idle workers on bursts, resets `look.rest_ns = MS_WORKER_BEAT_NS` when queued work exists (never clamping `wait` up to `look.rest_ns`), and `promise_work_pending()` skips clock reads when queues are empty.
- **Exact remote/spread state & cancel race closure (`promise.c`, `promise_end.c`, `promise_wait.c`, `worker.c`, `park.c`):**
  - `send_work()` sets `FLAG_REMOTE | FLAG_REMOTE_WAKE | FLAG_SPREAD`, `cold->closure = NULL`, `cold->runner = target`. `ms_promise_start_spread()` balances `assigned[]` on `target == self` and failure; `work_ended()` releases `FLAG_SPREAD` once. `ms_workers_spread_pick()` uses `uint64_t` scoring; `ms_workers_shutdown()` clears `assigned[]`.
  - `promise_request_cancel(MsPromise id)` claims `FLAG_QUEUED` work (immediately cancelling + dropping + waking if ours, or falling through to `FLAG_REMOTE` if stolen), drains mail (re-entrancy guarded by `MsSched.draining_mail`) before setting `FLAG_WANT_CANCEL`, and increments per-slot `want_cancel` with `seq_cst` followed by one more `ms_sched_drain_mail()` to close the race with quiet `MAIL_STARTED`.
- **Single-wakeup stolen completion (`promise.c`, `task.h`, `scheduler.h`, `task.c`, `isolate.c`):**
  - `ms_isolate_post_quiet()` skips `slot->wake()` unless `slot->want_cancel != 0` (Dekker-paired with `ms_isolate_want_cancel_add(+1)` + mail drain).
  - `Taken` embeds `MsMail mail` as its first member plus an inline 3-word result buffer (`small[3]`, `block`, `desc`, `has_result`, `small_result`, `failed`), attached to **`MsTask.taken`** (never `_Thread_local`). `ms_promise_put()` stores stolen results directly into `taken`, and `send_ended()` transfers ownership of `taken` via `&taken->mail` (`MAIL_ENDED`), preserving `FLAG_TIMED_OUT | FLAG_STOPPED` error precedence and freeing undelivered payloads in `discard_mail()`.

### 2. Taskless remote ops & lean `wait_all` (`promise_remote.c`, `group.c`, `promise.ms`)

- **Inline non-parking remote ops (`promise_remote.c`):** run provably non-parking ops (`ASK_OUTCOME`, `ASK_WATCH_OUTCOME`, `ASK_TAKE`, `ASK_LIMIT`, `ASK_REPORT`, `ASK_PROBE`, `ASK_GROUPED`, `ASK_DRAIN`, plus non-parking `ASK_CANCEL`/`ASK_ON_CANCEL`/`ASK_DROP`) directly in `ms_remote_serve()` without spawning a detached task. Combine outcome check and watch registration in `ASK_WATCH_OUTCOME` using a shielded `ask.token` and a separate unshielded `watch` token in `ask.argument`.
- **Lean `wait_all` (`group.h`, `group.c`, `src/stdlib/concurrency/promise.ms`):** return `MS_RUN_DONE = 3` from `ms_promise_run_watched()` when already settled (skipping yielding `.done()` on fresh heads), store `List[Slot[T]?]` initialized to `null` (zero placeholder `Error` allocations), and build `results` in one pop pass + in-place `results.reverse()`.

### 3. HTTP concurrency fixes & zero-copy stealing (`src/runtime/std/`)

- **`net_network.c`:** collect closed members in `sweep()` under `network->lock`, release `network->lock`, then call `drop_object()` so cooperatively parking HTTP client drops never deadlock on `network->lock`.
- **`http_engine.c`:** check `ms_sched_can_park()` (`current != NULL && state == MS_STATE_RUNNING && poll.wait != NULL && !draining_mail`), fall back to `uv_sem_t` whenever `done.token == 0`, and loop `ms_token_park` until `result == 0`.
- **`http_serve_h2.c` & `http_serve_conn.c`:** wrap `hand_over()` in `ms_shield_enter()`/`ms_shield_exit()`; start `WRITER_GRACE_NS` in `wind_down()` only once `owner->count == 0`; pass `-1` (not `MS_NO_DEADLINE`) when no timer is needed.
- **`http_serve_steal.c`, `net_core.h`, `net_conn.c`, `http_serve_conn.c`:** replace raw busy-spins with `MsSpin`, pre-allocate `batch` outside `from->lock`, and move `read->data` zero-copy into `MsBytes` -> `conn->in`.

## Fit with the language

- **Memory model:** single-owner values move through `Taken`, `Slot[T]?`, and `MsBytes` without extra copies or shared mutable state.
- **Platforms:** identical C11 atomics, scheduler tokens, and `MsSpin` on Linux, macOS, and Windows; zero platform-specific branches.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/{queue,isolate,worker,task,scheduler,park,promise*}.*` | separate `tail` line, `oldest_out`, `ms_isolate_bound`, quiet `MAIL_STARTED` + `want_cancel`, `Taken` result folding, `own_beat`, spread accounting, `promise_request_cancel` | `core_unit`, `promise-*`, `make stress-sched`, `make cancel-sweep`, `make leak-check` |
| `src/runtime/core/{promise_remote,group}.*`, `src/stdlib/concurrency/promise.ms` | inline non-parking remote ops + `ASK_WATCH_OUTCOME`, `MS_RUN_DONE`, `Slot[T]?` `wait_all` | `promise-semantics`, `promise-cross-thread`, `bench/perf/wait-all`, `bench/perf/mailbox` |
| `src/runtime/std/{net_network,http_engine,http_serve_h2,http_serve_conn,http_serve_steal,net_conn,net_core}.*` | unlocked `sweep()`, hardened `submit_and_wait()`, shielded `hand_over()`, `MsSpin`, zero-copy steal | `http-*`, `http-long-handler-does-not-hold-*`, `make leak-check` |

## Alternatives considered

- **Do nothing:** leaves the 1 ms creator stall, 200 µs clamp, silent timeout cancel drop on queued/`Spread` promises, 3 wakeups per stolen promise, $N$ dummy `Error` allocations in `wait_all`, and the `net_network.c` mutex-across-park deadlock exposed by `#7461`.
- **Drop `MS_WORKER_BEAT_NS` (20 µs) to 0:** rejected; stealing a 60 ns inline promise on push regresses `async-primitives` `inline` from ~70 ns to ~2,000 ns.
- **Keep `MAIL_STARTED` waking unconditionally:** rejected; adds an OS wakeup on every stolen promise even when no cancel ever arrives, whereas `want_cancel` Dekker pairing wakes only the rare cancelled case.

## Stages

All three stages ship together in this PR because `ms_sched_can_park()` / `draining_mail` bridge the core scheduler and HTTP engine fences, and all verification targets cover the full runtime surface.

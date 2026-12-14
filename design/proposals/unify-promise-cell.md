# Unify `Promise` Cell and Delete `PremAsk` RPC

## Problem

`src/runtime/core/promise{,_end,_wait}.c` and `promise_table.h` (2,120 LOC across 5 files)
split every promise across two separate tables:

1. `promise_hot_dir[MS_MAX_ISOLATES][PROMISE_CHUNKS]`: non-moving chunks of `Hot`
   (`state`, `flags`, `generation`, `token`) readable from any isolate.
2. `_Thread_local promise_table.cold`: a reallocating `ColdList` owned exclusively by the
   creating isolate.

Because foreign isolates cannot safely address `Cold`, cross-isolate promise operations
(`wait`, `take`, `cancel`, `limit`, `on_cancel`, `end`, `drop`, `fault_report`,
`run_inline`) go through a synchronous RPC layer (`PremAsk` / `MS_MAIL_ASK` / `ms_remote_*`,
~260 LOC) plus a per-isolate `WatchList` (`MS_MAIL_WATCH`), a `PrmTaken` result-buffering
wrapper (`ms_task_taken` / `ms_task_set_taken`), and a `MAIL_STARTED` / `FLAG_WANT_CANCEL`
/ `ms_isolate_post_quiet` / `IsoSlot.want_cancel` handshake just to cancel a remote task
before its `runner_task` arrives. In addition, dead I/O promise hooks (`MsPromiseRetry`,
`ms_promise_on_drop`, `ms_promise_io_done*`, `ms_promise_set_remote_wake`,
`ms_group_member_remote`) remain with zero external callers.

## Proposed Design

1. **Single generational `MsPromiseCell` chunk table:**
   - Replace `Hot` + `Cold` with one `MsPromiseCell` stored in non-moving chunks
     `promise_dir[MS_MAX_ISOLATES][PROMISE_CHUNKS]` (512 cells/chunk, freed only at process
     exit via `ms_release_at_exit`). Any isolate resolves an `MsPromise` ID in O(1) without
     locks.
   - Pack `(gen:24, state:4, flags:16)` into a single `_Atomic uint64_t meta` so a single
     acquire load yields a consistent snapshot and CAS atomically verifies generation.
   - Store `_Atomic uint64_t waiter` (single wake slot holding either a local
     `PRK_WORD_TASK` or a cross-isolate `MsToken`), `_Atomic uint32_t runner_iso`,
     `_Atomic uint64_t runner_task`, `_Atomic int64_t limit`, and `_Atomic int64_t cancel`
     directly in `MsPromiseCell`, alongside the inline 24-byte `small[3]` / `result` / `desc`
     slots.

2. **Delete `PremAsk` RPC, `WatchList`, `PrmTaken`, and `MAIL_STARTED`/`want_cancel`:**
   - **Wait & `wait_any`:** Local waiters still use zero-allocation `ms_task_wait_word()` +
     `ms_task_park_word()`. Foreign waiters install an `MS_TOKEN_REMOTE` token directly into
     `cell->waiter` with `seq_cst` Dekker ordering against `cell->meta`, then park locally.
     `prm_post_waiter` dispatches both `PRK_WORD_TASK` (local or via `MS_MAIL_TOKEN` to the
     owner isolate) and `MsToken` (local or `ms_token_post_remote`).
   - **Result production (`ms_promise_put`):** Remote/stolen runners write `small`/`result`
     and `desc` directly into `cell` and set `FLAG_HELD | FLAG_HAS_RESULT` via CAS on `meta`,
     then send a lean `MAIL_ENDED` carrying only `(status, MsFaultText)`. `PrmTaken` and
     `ms_task_{set_,}taken` are deleted.
   - **Cancellation:** Running tasks (local and remote) publish `runner_iso` + `runner_task`
     with `seq_cst` and immediately check `FLAG_STOPPED | FLAG_TIMED_OUT` in `meta`,
     cancelling themselves if already requested. Cancelers set `FLAG_STOPPED` (`seq_cst`)
     and load `runner_task` (`seq_cst`): if non-zero, cancel directly (`ms_task_cancel` or
     `MAIL_CANCEL`); otherwise `MS_MAIL_CANCEL_ID` handles queued/deferred/sleep promises on
     the owner. `MAIL_STARTED`, `FLAG_WANT_CANCEL`, `ms_isolate_post_quiet`,
     `ms_isolate_want_cancel_add`, and `IsoSlot.want_cancel` are deleted.
   - **Take, drop, end, limit, on_cancel, fault_report, run_inline:**
     - `take`: CAS `meta` from `(gen, STATE_OK, FLAG_HAS_RESULT)` to `(gen, STATE_TAKEN, 0)`,
       copy bytes out, and free locally or send fire-and-forget `MAIL_DROP` to the owner.
     - `drop`: call `end` if unsettled; if foreign and `FLAG_HAS_RESULT` is still set, claim
       and run `ms_slot_drop_owned` on the caller's own task, then send `MAIL_DROP` to the
       owner.
     - `end`: unregister `cancel`, cancel the work, and park shielded on `cell->waiter` until
       settled.
     - `limit`: store `cell->limit` atomically; arm locally or send fire-and-forget
       `MAIL_LIMIT` to the owner.
     - `on_cancel`: exchange `cell->cancel` atomically and use existing cross-isolate
       `ms_cancel_{un,}register`.
     - `fault_report`: acquire-load `meta` and clone `cell->report` directly.
     - `run_inline`: foreign callers can CAS-claim non-queued `FLAG_DEFERRED` closures, run
       them guarded, drop the closure, and post `MAIL_ENDED` to the owner.

3. **Delete dead I/O promise remnants & merge `promise_end.c` into `promise_wait.c`:**
   - Remove `MsPromiseRetry`, `ms_promise_on_drop`, `ms_promise_io_done*`,
     `ms_promise_set_remote_wake`, `ms_group_member_remote`, and the unused `promise.h`
     include in `src/runtime/entry/start.c`.
   - Merge the remaining lifecycle/teardown code from `promise_end.c` into `promise_wait.c`
     (keeping both `promise.c` and `promise_wait.c` well under the 1,000-line cap).
   - Keep all 25 exported `msrt_{promise,group,cancel}_*` ABI symbols unchanged.

## Invariants Preserved

- **Single-thread ownership of owner-local structures:** Only the owner isolate transitions
  `state` out of `STATE_PENDING`, unlinks `creator->started_head`, updates `grp_groups`,
  arms timers, and pushes rows onto `free_rows`.
- **No non-POD destructors in mail drain:** Foreign `drop` drops untaken results on the
  caller's own task before sending `MAIL_DROP`. If `MS_MAIL_CANCEL_ID` claims an unstarted
  deferred/queued closure during mail drain, it spawns a detached task to drop the closure
  and finish the promise.
- **Local deadlock detection:** `MS_TOKEN_REMOTE` is still set only for foreign, spread,
  elsewhere, or multi-worker queued promises.
- **`FLAG_HELD` timeout precedence:** A held `OK` value still wins over concurrent
  timeout/cancel, while a held `ERROR` value yields to timeout/cancel and drops the error.

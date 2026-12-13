# Move `Pipe[T]` to Stdlib Over Thin Spinlock + Token Primitives

## Problem

`src/runtime/core/pipe.c` (494 LOC) implements `Pipe[T]` as a type-erased C runtime
container using `MsTypeDesc` indirect calls, a global `pipe_table` chunk registry with
generational IDs, 24-byte `PipeItem` union slots, `MsPromise` allocations on every slow
read/flush, and a special `ms_promise_set_unread` callback wired into `promise.c` to push
items back onto a `front` ring when a reader promise is cancelled after taking an item.

None of `src/compiler/` references `msrt_pipe_*`. `Pipe[T]` is an `export opaque type` in
`src/stdlib/io/io.ms`.

## Proposed Design

1. **Monomorphized `PipeCell[T]` + `PipeHandle[T]` in `src/stdlib/internal/runtime/pipe.ms`:**
   - Heap-allocated via `ms_alloc_zeroed(buf_elem_size[PipeCell[T]]())` and accessed under
     a core spinlock via `buf_take_slot` / `buf_put_slot` (same pattern as `WsShared`).
   - `PipeHandle[T]` carries `{ lock Ptr[MsSpin], cell Ptr[PipeCell[T]] }` so `lock` is
     never loaded from inside `PipeCell[T]` concurrently with `buf_take_slot`/`buf_put_slot`.
   - `PipeCell[T]` fields:
     - `refs Int` (1 for `Pipe[T]`, +1 for `PipeSource[T]`, +1 per `PipeSink[T]`; cell is
       dropped and freed when `refs` reaches 0).
     - `writers Int`, `reader_open Bool`, `capacity UInt`.
     - `queue Deque[T]` (monomorphized inline storage — no `MsTypeDesc`, no per-item heap
       blocks).
     - `reader_token UInt64` (0 when no reader is parked; set to a remote wake token when
       parked).
     - `flushes List[UInt64]` (remote wake tokens of writers parked on backpressure/flush).

2. **Thin C primitives in `src/runtime/core/park.c` (~20 LOC):**
   - `msrt_spin_new` / `msrt_spin_lock` / `msrt_spin_unlock` / `msrt_spin_free` (thin
     wrappers over `MsSpin`).
   - `msrt_cancel_deliver()` and `msrt_cancel_point()` (256-op thread-local counter calling
     `ms_task_yield` + `ms_cancel_deliver` so uncontended tight loops still observe
     timeouts/cancellation).
   - Export `ms_token_new`, `ms_token_park`, `ms_token_post_remote`, and `ms_token_free`
     in `@std/internal/abi/runtime.ms`.

3. **Cancellation & timeouts without `pipe_unread`:**
   - Writers push into `queue` and wake `reader_token` *without* popping the item.
   - A parked reader wakes, re-acquires the lock, clears `reader_token`, frees the token,
     checks `MS_WAIT_TIMEOUT` (returning `ETIMEDOUT`) and `MS_WAIT_CANCELLED` (calling
     `msrt_cancel_deliver()` and returning `ECANCELED`), and only pops from `queue` if
     not cancelled or timed out.
   - If cancelled before popping, the item stays at the front of `queue` — no `pipe_unread`
     hook or `front` ring is needed.
   - Dropping queued items on `close_reader` and posting wake tokens always happen outside
     the spinlock so user destructors never run under `MsSpin`.

4. **Deletions:**
   - Delete `src/runtime/core/pipe.c` (494 LOC) and `src/runtime/core/pipe.h` (11 LOC).
   - Remove `ms_pipe_release_all()` from `src/runtime/entry/start.c`.
   - Remove `prm_unread_hook`, `ms_promise_set_unread`, `MsPromiseUnread`, and the `pipe`
     field/param from `src/runtime/core/promise.{h,c}` and `promise_end.c`.
   - Remove the 9 `msrt_pipe_*` declarations from `src/stdlib/internal/abi/runtime.ms` and
     the pipe wrappers from `src/stdlib/internal/runtime/promises.ms`.

## Invariants & Edge Cases

- **Double-close safety:** `Pipe.close`, `PipeSource.close`, and `PipeSink.close` null out
  `self.cell` so repeat close is a no-op.
- **Concurrent read detection:** If `reader_token != 0` when a reader tries to park, fault
  with `"a read is already waiting"` (matching `pipe.c`).
- **Backpressure & flush:** `write` pushes and wakes reader; if `queue.length() > capacity`,
  it calls `flush()`, which parks on a token in `flushes` until `queue.length() <= capacity`
  or `not reader_open`. When `reader` pops and `queue.length() <= capacity`, or when
  `close_reader` runs, all `flushes` tokens are detached and woken outside the lock.
- **Cross-isolate safety:** `MsSpin` + `MS_TOKEN_REMOTE` + `ms_token_post_remote` work
  across any OS thread / isolate.
- **No `tools/ms1/` breakage:** `tools/ms1/` only lists `msrt_pipe_*` as string names in
  its native-sigs table; `ms check tools/ms1/cli/ms.toml` does not link against `pipe.c`.

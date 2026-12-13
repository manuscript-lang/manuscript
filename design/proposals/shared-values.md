# Shared values

* Status: **Accepted and implemented** (2026-12-12, approved by owner).
* Authors: Claude & Antigravity, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: `src/stdlib/shared.ms`, `src/runtime/core/shared.c`, `src/tooling/lint_shared.c`, `tests/lang/stdlib/shared.ms`
* Direction: Chinmay, 2026-12-09 & 2026-12-12:
  - "what it would take to support a Rc/Arc in manuscript".
  - On the first draft (plain-data payload, no edit, always-atomic counts): "unnecessarily restrictive ... data restricting, no function, unnecessary promotion to atomic, how can we do this cleanly".
  - On review of PR #8894 (2026-12-12): approved `Shared[T Clonable]` (forbidding `Closeable` resources so `close()` is never silently skipped), `take()`, `equals()`, `hash()`, and `MSL163` lint against `Shared[Scalar]`.
* Precondition: the checker fix "no read of an owner during its `var` borrow" (PR #8890), which closes the one way `edit` could build a cycle.

## Summary

- Problem: when several owners keep one big value, each needs its own deep `.clone()`.
- Change: one stdlib type, `Shared[T Clonable]` (`@std/shared.ms`). Its `.clone()` adds an owner in O(1). `edit()` copies on write and `take()` moves out in O(1) when unique, so `Shared[T]` behaves like `T` (`equals`/`hash` included). Counts are plain on the thread that made the value and atomic elsewhere, with no marking and no compiler change.

## Motivation

- Measured (`ms build`, Release, 4-core Xeon VM): a 20k-entry `Config` cloned into 64 `Worker` records takes 105 ms, and peak RSS is 155 MB against 13 MB for one copy (`clone-cost.ms` in the project files).
- Borrowing does not cover holders that outlive the scope: records kept in a list, a promise that owns its captures, one snapshot sent to many pipes.

## Proposed solution

```manuscript
import Shared, shared from "@std/shared.ms"

fn add_host(var cfg &Shared[Config], host String) Void {
	var c = cfg.edit() // sole owner: in place; otherwise copy first
	c.hosts.append(host)
}

cfg := shared(Config(port: 8080, hosts: ["a"]))
var mine = cfg.clone() // +1 owner, no copy
add_host(mine, "b") // mine copies; cfg still has one host
n := cfg.get().hosts.length() // a borrow
```

## Detailed design

### API (`src/stdlib/shared.ms`)

```manuscript
export opaque type Shared[T Clonable] { cell Ptr[UInt8]? }
export fn shared[T Clonable](value T) Shared[T] // moves value into a new block
fn Shared[T].clone() Shared[T] // +1 owner
fn move Shared[T].drop() Void // the last owner drops the value
fn hold Shared[T].get() &T // read
fn Shared[T].is_unique() Bool
fn var hold Shared[T].edit() &T // in place if unique, else copy first
fn move Shared[T].take() T // moves out in O(1) if unique with no queued merge, else clones
fn Shared[T Equal & Clonable].equals(other &Shared[T]) Bool // value equality (`self.get() == other.get()`)
fn Shared[T Hashable & Clonable].hash() Int
```

- **Value semantics.** No owner sees another owner's change. So the rule that concurrent code never changes a shared value still holds. Shared mutable state stays one owner plus a pipe.
- **Any `Clonable` payload.** Data, collections, functions/closures (`MS_TY_FUNCTION`) and non-`Closeable` interfaces (`MS_TY_CONTRACT`) are all `Clonable` and allowed. `Closeable` resources (such as `Pipe` or user types with `close()`) and look records (`&T` fields) are rejected at compile time because `Closeable.close()` runs at lexical scope exit, not through `MsTypeDesc->drop`, and resources stay single-owner.
- **Written in Manuscript** over the raw-memory intrinsics, like `StdList`. The runtime only counts; the value is dropped through its type descriptor, which the compiler already passes to generic externs. No compiler, MIR or backend code changes.
- **Agent lint (`MSL163`).** Warns when `shared(x)` wraps a plain scalar (`Int`, `Bool`, `Float`, etc.), which already copies in registers without heap allocation.

### Counting: biased counts (`src/runtime/core/shared.c`)

- A block is a 32-byte head and the value. The head holds the descriptor, the owner thread (isolate), a plain `local` count and an atomic `word`.
- The owner thread counts in `local` with plain loads and stores. Other threads count in `word` with atomics. A value that never leaves its thread pays no atomic.
- `word` may go below zero: another thread dropped a reference the owner counted. The first thread to take it below zero sets QUEUED and mails the owner (the isolate mail queue that already carries promise events). The owner merges `local` into `word` and from then on all threads count atomically. Whoever takes the count to zero drops the value.
- One merge per block, enforced by two flag bits in `word` (QUEUED, MERGED) updated with compare-and-swap.
- The owner is named by its isolate token (`ms_isolate_token`, slot extracted via `ms_isolate_token_slot`), unique to one registration of one thread and 0 on threads with none, so a later holder of the same slot never counts in `local`. Blocks made with no token start merged.
- The token turns 0 before the slot stops taking mail. So when a post fails, the old owner counts no more, and the dropping thread merges in its place. A merge holds one extra reference while it clears `local`, since once MERGED shows another thread may drop the rest.
- `msrt_shared_try_take` allows `take()` to move `T` out and free the shell only when the caller is the sole owner *and* no merge mail is queued (`owned_here && local == 1 && word == 0`, or `(word & SH_MERGED) != 0 && count == 1`), preventing any use-after-free against in-flight mail.
- `isolate.c` closes a stopped slot's mail list (`ISO_MAIL_CLOSED`), so a post either lands before the stop (and is merged by the discard) or fails.
- Deep chains drop through the runtime's bounded drop queue (`msrt_drop_enter`), so a 30M-node chain drops without stack growth.

### Cycles

- To store `s` inside its own value you need in-place access, which needs `s` to be the only owner. Then no other owner exists to store. So `edit` builds only DAGs, given PR #8890 (before it, `var n = s.edit(); n.next = s.clone()` passed the checker).
- Forbidding `Closeable` resources closes direct `Pipe` cycles (`Shared[Pipe[...]]`).
- **Remaining gap.** A stored closure that owns a `Pipe` writer can still be called through `get()`: `s.get().run(s.clone())` puts `s` into a queue its own value reaches. The type `fn(...)` does not say what a closure owns, so no static rule catches it. Accepted as rare; a later Debug live-block report names it.

## Measured benefit

`ms build` Release, same VM, 100M `clone()` + drop of a `Shared[Config]` on one thread (median of 3):

| Count | Time per clone + drop |
| --- | --- |
| biased (this change) | 6.6 ns |
| always atomic (same code, owner forced off) | 21.5 ns |
| borrow, no clone | 0.3 ns |

- 10M `shared(Node)` links built and dropped as 5 chains: 0.7 s. 8 threads × 100k clones of one value, 20 rounds: 1.0 s, `allocated: 0` at exit.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/shared.c`, `isolate.c`, `isolate.h` | biased count, `MS_MAIL_SHARED` merge mail, isolate token + slot helper, closed mail list, `try_take`/`free_shell` | `shared_unit` (no-isolate, mail merge, merge on stop, merge by poster, `try_take` with/without queued mail, NULL release); `shared.ms` threads case; leak check |
| `src/stdlib/shared.ms`, `internal/abi/runtime.ms` | `Shared[T Clonable]`, `take`, `equals`, `hash`, externs | `tests/lang/stdlib/shared.ms` (8 tests), `tests/diagnostics/ownership/shared-rejects-resource.ms` |
| `src/tooling/lint_shared.c`, `lint_rules.c`, `lint.c`, `lint.h` | `MSL163` warning on `Shared[Scalar]` | `tests/commands/check/lint-shared-scalar` |
| `tests/lsp/aliases`, `tests/commands/search/no-args` | new module listed | recorded |

## Alternatives considered

- **Do nothing.** Keep `.clone()` and indexes. The cost above stays.
- **Unbounded `Shared[T]` allowing `Closeable` resources.** Silently skipped `Closeable.close()` (which runs at lexical scope exit, not in `MsTypeDesc->drop`), broke single-owner resource guarantees, and allowed direct `Pipe` cycles.
- **Read-only, plain data, always atomic** (first draft). Rejected by the owner as too restrictive; always atomic is 3.3× slower on single-threaded clones.
- **Marked counts** (plain until a value crosses a thread, then atomic): needs a walk at every promise and pipe crossing and new closure glue in MIR. Biased counts need neither.
- **Rc and Arc as two types.** Every signature would pick a thread policy.
- **`Weak[T]`.** Fights copy-on-write: after a copy, children point at the stale parent.
- **A built-in compiler type** (`MS_KIND_SHARED` object). Needs lowering and backend glue; the stdlib version needs none.
